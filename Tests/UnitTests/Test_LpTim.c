/**
 * \author Mr.Nobody
 * \file Test_LpTim.c
 * \ingroup LpTim
 * \brief LpTim module unit tests (STM32H7 and STM32H7R / STM32H7S)
 *
 * The register access is emulated by RegMem, the Rcc / Nvic / Gpio / Exti modules are mocked.
 * The HW model confirms every register write (ARROK, CMPOK / CMP1OK, CMP2OK, REPOK, DIEROK). The
 * RCC reset of the restore (device erratum AB#2436) is counted by stubs; RegMem keeps the register
 * values over the reset, the tests check the values the module writes.
 *
 * The classic STM32H7 lines have the older LPTIM (LPTIM_IER, LPTIM_CMP, the single output), the
 * STM32H7R / STM32H7S lines the LPTIM of STM32H5 on LPTIM1 .. LPTIM3 and the single output on
 * LPTIM4 / LPTIM5: the tests use the family block of their expectations.
 *
 */

/* ============================= INCLUDES =================================== */
#include "unity.h"                          /* Unity testing framework        */
#include "RegMem.h"                         /* Register memory emulation      */
#include "CmsisHost.h"                      /* Core intrinsics emulation      */
#include "LpTim_Port.h"                     /* Module under test              */
#include "LpTim.h"                          /* Private interface (test only)  */
#include "LpTim_Reg.h"                      /* Register access (test only)    */
#include "MockRcc_Port.h"                   /* RCC module mock                */
#include "MockNvic_Port.h"                  /* NVIC module mock                */
#include "MockGpio_Port.h"                  /* GPIO module mock                */
#include "MockExti_Port.h"                  /* EXTI module mock                */

/* ======================= FORWARD DECLARATIONS ============================= */

static void                 UtLpTim_HwModel_Confirm     ( void );
static rcc_RequestState_t   UtLpTim_RccResetActiveStub  ( rcc_PeriphId_t periphId, int callCnt );
static rcc_RequestState_t   UtLpTim_RccResetInactiveStub( rcc_PeriphId_t periphId, int callCnt );
static nvic_RequestState_t  UtLpTim_NvicSetHandlerStub  ( nvic_PeriphIrqList_t irqId,
                                                          const nvic_IsrCallback_t irqHandler,
                                                          int callCnt );
static void                 UtLpTim_InitInstance        ( lpTim_PeriphId_t periphId,
                                                          lpTim_ClkSource_t clkSrc,
                                                          nvic_PeriphIrqList_t irqId,
                                                          lpTim_Mode_t mode,
                                                          lpTim_Period_us_t period );
static void                 UtLpTim_InitNominal         ( lpTim_Period_us_t period );
static void                 UtLpTim_InitSingleOutput    ( void );
static lpTim_RequestState_t UtLpTim_ConfigChannel       ( lpTim_PeriphId_t periphId,
                                                          lpTim_ChannelId_t channelId,
                                                          lpTim_ChannelMode_t mode,
                                                          lpTim_Polarity_t polarity );
static void                 UtLpTim_Callback            ( void );

/* ========================= SYMBOLIC CONSTANTS ============================= */

/** Kernel clock frequency returned by the Rcc mock (Hz) */
#define UT_LPTIM_CLK_HZ              ( 4000000u )

/** Nominal period (us): 4000 kernel clock ticks, prescaler 1 */
#define UT_LPTIM_PERIOD_US           ( 1000u )

/** Short period (us) */
#define UT_LPTIM_PERIOD_SHORT_US     ( 500u )

/** Long period (us): prescaler 8 at the 4 MHz kernel clock */
#define UT_LPTIM_PERIOD_LONG_US      ( 100000u )

/** Period that does not fit the 16-bit counter at prescaler 1 (us) */
#define UT_LPTIM_PERIOD_TOO_LONG_US  ( 20000u )

/** Counter / capture value preset in the registers */
#define UT_LPTIM_COUNTER_PRESET      ( 123u )

/** PWM duty cycle used by the tests (0.1 %) */
#define UT_LPTIM_DUTY_PERMILLE       ( 250u )

/** Smallest and largest PWM duty cycle (0.1 %) */
#define UT_LPTIM_DUTY_MIN            ( 0u )
#define UT_LPTIM_DUTY_MAX            ( 1000u )

/** Permille base of the duty cycle */
#define UT_LPTIM_PERMILLE_BASE       ( 1000u )

/** Timeout of LpTim_Set_Timeout() (us) */
#define UT_LPTIM_TIMEOUT_US          ( 2000u )

/** Repetition value written by the repetition test */
#define UT_LPTIM_REPETITION          ( 3u )

/** Count of RCC reset pulses of one restore of the instance */
#define UT_LPTIM_RESET_PULSE         ( 1u )

/** Count of DSB instructions at the end of the interrupt service routine */
#define UT_LPTIM_ISR_DSB_CNT         ( 1u )

/** Register views and bits of the two LPTIM variants */
#if defined(STM32H7RS)
#define UT_LPTIM_DIER( INSTANCE )    ( (INSTANCE)->DIER )
#define UT_LPTIM_CCR1( INSTANCE )    ( (INSTANCE)->CCR1 )
#define UT_LPTIM_IRQ_UPDATE          ( LPTIM_DIER_UEIE )
#define UT_LPTIM_ISR_UPDATE          ( LPTIM_ISR_UE )
#define UT_LPTIM_CONFIRM_MASK        ( LPTIM_ISR_ARROK | LPTIM_ISR_CMP1OK | LPTIM_ISR_CMP2OK | LPTIM_ISR_REPOK | \
                                       LPTIM_ISR_DIEROK )
/** Instance with the single output and without the encoder mode */
#define UT_LPTIM_SINGLE_PERIPH       ( LPTIM_PERIPH_4 )
#define UT_LPTIM_SINGLE_CLK_SRC      ( LPTIM_CLK_SRC_LPTIM4_PCLK4 )
#define UT_LPTIM_SINGLE_IRQ          ( NVIC_PERIPH_IRQ_LPTIM4 )
#define UT_LPTIM_SINGLE_INSTANCE     ( LPTIM4 )
/** Instance without the encoder mode (another than the single output one) */
#define UT_LPTIM_NO_ENC_PERIPH       ( LPTIM_PERIPH_5 )
#define UT_LPTIM_NO_ENC_CLK_SRC      ( LPTIM_CLK_SRC_LPTIM5_PCLK4 )
#define UT_LPTIM_NO_ENC_IRQ          ( NVIC_PERIPH_IRQ_LPTIM5 )
#else
#define UT_LPTIM_DIER( INSTANCE )    ( (INSTANCE)->IER )
#define UT_LPTIM_CCR1( INSTANCE )    ( (INSTANCE)->CMP )
#define UT_LPTIM_IRQ_UPDATE          ( LPTIM_IER_ARRMIE )
#define UT_LPTIM_ISR_UPDATE          ( LPTIM_ISR_ARRM )
#define UT_LPTIM_CONFIRM_MASK        ( LPTIM_ISR_ARROK | LPTIM_ISR_CMPOK )
/** Instance with the single output (every instance of the older LPTIM) */
#define UT_LPTIM_SINGLE_PERIPH       ( LPTIM_PERIPH_1 )
#define UT_LPTIM_SINGLE_CLK_SRC      ( LPTIM_CLK_SRC_LPTIM1_PCLK1 )
#define UT_LPTIM_SINGLE_IRQ          ( NVIC_PERIPH_IRQ_LPTIM1 )
#define UT_LPTIM_SINGLE_INSTANCE     ( LPTIM1 )
/** Instance without the encoder mode */
#define UT_LPTIM_NO_ENC_PERIPH       ( LPTIM_PERIPH_3 )
#define UT_LPTIM_NO_ENC_CLK_SRC      ( LPTIM_CLK_SRC_LPTIM3_PCLK4 )
#define UT_LPTIM_NO_ENC_IRQ          ( NVIC_PERIPH_IRQ_LPTIM3 )
#endif /* STM32H7RS */

/** Messages of the tests that apply to one variant only */
#define UT_LPTIM_NO_CHANNELS_MSG     "Older LPTIM of the classic STM32H7 lines: no capture / compare channels"
#define UT_LPTIM_CHANNELS_MSG        "STM32H7R / STM32H7S LPTIM1: capture / compare channels, LPTIM_DIER written live"

/* ========================== LOCAL VARIABLES ================================ */

/** Count of calls of the test callback */
static uint32_t utLpTim_CallbackCnt;

/** Count of Rcc_Set_ResetActive() / Rcc_Set_ResetInactive() calls (RCC reset pulses of the restore) */
static uint32_t utLpTim_ResetActiveCnt;
static uint32_t utLpTim_ResetInactiveCnt;

/** Return value of the Rcc reset stubs */
static rcc_RequestState_t utLpTim_ResetRetState;

/** Interrupt handler registered through Nvic_Set_PeriphIrq_Handler() */
static nvic_IsrCallback_t utLpTim_IsrHandler;

/* ============================ TEST FIXTURE ================================= */

void setUp( void )
{
    TEST_ASSERT_EQUAL( REGMEM_REQUEST_OK, RegMem_Reset() );

    utLpTim_CallbackCnt      = 0u;
    utLpTim_ResetActiveCnt   = 0u;
    utLpTim_ResetInactiveCnt = 0u;
    utLpTim_ResetRetState    = RCC_REQUEST_OK;
    utLpTim_IsrHandler       = LPTIM_NULL_PTR;

    Rcc_Set_ResetActive_StubWithCallback( UtLpTim_RccResetActiveStub );
    Rcc_Set_ResetInactive_StubWithCallback( UtLpTim_RccResetInactiveStub );
}


void tearDown( void )
{
    ( void )RegMem_Set_ModelInactive();

    for( uint32_t periphIdx = 0u; LPTIM_PERIPH_CNT > periphIdx; periphIdx++ )
    {
        Nvic_Set_PeriphIrq_Inactive_IgnoreAndReturn( NVIC_REQUEST_OK );
        Rcc_Set_PeriphInactive_IgnoreAndReturn( RCC_REQUEST_OK );
        Exti_Set_LineInactive_IgnoreAndReturn( EXTI_REQUEST_OK );
        ( void )LpTim_Deinit( (lpTim_PeriphId_t)periphIdx );
    }
}

/* ============================ HELPER FUNCTIONS ============================== */

/** HW model: every register write of every instance is immediately confirmed */
static void UtLpTim_HwModel_Confirm( void )
{
#if defined(LPTIM1)
    ( void )__atomic_or_fetch( &LPTIM1->ISR, UT_LPTIM_CONFIRM_MASK, __ATOMIC_SEQ_CST );
#endif
#if defined(LPTIM3)
    ( void )__atomic_or_fetch( &LPTIM3->ISR, UT_LPTIM_CONFIRM_MASK, __ATOMIC_SEQ_CST );
#endif
#if defined(LPTIM4)
    ( void )__atomic_or_fetch( &LPTIM4->ISR, UT_LPTIM_CONFIRM_MASK, __ATOMIC_SEQ_CST );
#endif
#if defined(LPTIM5)
    ( void )__atomic_or_fetch( &LPTIM5->ISR, UT_LPTIM_CONFIRM_MASK, __ATOMIC_SEQ_CST );
#endif
}


/** Rcc_Set_ResetActive() stub: counts the calls */
static rcc_RequestState_t UtLpTim_RccResetActiveStub( rcc_PeriphId_t periphId, int callCnt )
{
    ( void )periphId;
    ( void )callCnt;

    utLpTim_ResetActiveCnt++;

    return ( utLpTim_ResetRetState );
}


/** Rcc_Set_ResetInactive() stub: counts the calls */
static rcc_RequestState_t UtLpTim_RccResetInactiveStub( rcc_PeriphId_t periphId, int callCnt )
{
    ( void )periphId;
    ( void )callCnt;

    utLpTim_ResetInactiveCnt++;

    return ( utLpTim_ResetRetState );
}


/** Nvic_Set_PeriphIrq_Handler() stub: keeps the registered interrupt handler */
static nvic_RequestState_t UtLpTim_NvicSetHandlerStub( nvic_PeriphIrqList_t irqId,
                                                       const nvic_IsrCallback_t irqHandler,
                                                       int callCnt )
{
    ( void )irqId;
    ( void )callCnt;

    utLpTim_IsrHandler = irqHandler;

    return ( NVIC_REQUEST_OK );
}


/** Initializes an instance (bus clock source, no wake-up line), expects success */
static void UtLpTim_InitInstance( lpTim_PeriphId_t periphId,
                                  lpTim_ClkSource_t clkSrc,
                                  nvic_PeriphIrqList_t irqId,
                                  lpTim_Mode_t mode,
                                  lpTim_Period_us_t period )
{
    lpTim_Config_t lpTimConfig;
    rcc_FreqHz_t   clkHz = UT_LPTIM_CLK_HZ;

    TEST_ASSERT_EQUAL( REGMEM_REQUEST_OK, RegMem_Set_ModelActive( UtLpTim_HwModel_Confirm ) );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_DefaultConfig( &lpTimConfig ) );
    lpTimConfig.PeriphId = periphId;
    lpTimConfig.ClkSrc   = clkSrc;
    lpTimConfig.Mode     = mode;
    lpTimConfig.Period   = period;

    Rcc_Set_PeriphActive_ExpectAndReturn( RCC_PERIPH_ID_CNT, RCC_REQUEST_OK );
    Rcc_Set_PeriphActive_IgnoreArg_periphId();
    Rcc_Get_PeriphClk_ExpectAndReturn( RCC_PERIPH_ID_CNT, LPTIM_NULL_PTR, RCC_REQUEST_OK );
    Rcc_Get_PeriphClk_IgnoreArg_periphId();
    Rcc_Get_PeriphClk_IgnoreArg_periphClk();
    Rcc_Get_PeriphClk_ReturnThruPtr_periphClk( &clkHz );
    Nvic_Set_PeriphIrq_Handler_StubWithCallback( UtLpTim_NvicSetHandlerStub );
    Nvic_Set_PeriphIrq_Prio_ExpectAndReturn( irqId, 0u, NVIC_REQUEST_OK );
    Nvic_Set_PeriphIrq_Active_ExpectAndReturn( irqId, NVIC_REQUEST_OK );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Init( &lpTimConfig ) );
}


/** Initializes LPTIM_PERIPH_1 in the time base mode with the given period (APB1 clock), expects success */
static void UtLpTim_InitNominal( lpTim_Period_us_t period )
{
    UtLpTim_InitInstance( LPTIM_PERIPH_1,
                          LPTIM_CLK_SRC_LPTIM1_PCLK1,
                          NVIC_PERIPH_IRQ_LPTIM1,
                          LPTIM_MODE_TIMEBASE,
                          period );
}


/** Initializes the instance with the single output in the time base mode, expects success */
static void UtLpTim_InitSingleOutput( void )
{
    UtLpTim_InitInstance( UT_LPTIM_SINGLE_PERIPH,
                          UT_LPTIM_SINGLE_CLK_SRC,
                          UT_LPTIM_SINGLE_IRQ,
                          LPTIM_MODE_TIMEBASE,
                          UT_LPTIM_PERIOD_US );
}


/** Configures a channel without an input filter */
static lpTim_RequestState_t UtLpTim_ConfigChannel( lpTim_PeriphId_t periphId,
                                                   lpTim_ChannelId_t channelId,
                                                   lpTim_ChannelMode_t mode,
                                                   lpTim_Polarity_t polarity )
{
    lpTim_ChannelConfig_t channelConfig;

    channelConfig.Mode        = mode;
    channelConfig.Polarity    = polarity;
    channelConfig.InputFilter = LPTIM_FILTER_NONE;

    return ( LpTim_Set_ChannelConfig( periphId, channelId, &channelConfig ) );
}


/** Test callback, counts its own calls */
static void UtLpTim_Callback( void )
{
    utLpTim_CallbackCnt++;
}

/* ============================== TEST CASES =================================== */

/**
 * \brief Verifies the module version is reported.
 *
 * \par Expected results
 * LpTim_Get_ModuleVersion() returns a version with Major == 1.
 */
void Ut_LpTim_Get_ModuleVersion_ReturnsVersion( void )
{
    lpTim_ModuleVersion_t version = LpTim_Get_ModuleVersion();

    TEST_ASSERT_EQUAL( 1u, version.Major );
}


/**
 * \brief Verifies the default configuration.
 *
 * \par Expected results
 * LpTim_Get_DefaultConfig() returns LPTIM_REQUEST_OK with LPTIM1 on its APB1 clock, the time base mode,
 * the continuous start and no trigger; an LPTIM_NULL_PTR pointer is rejected.
 */
void Ut_LpTim_Get_DefaultConfig_Nominal( void )
{
    lpTim_Config_t lpTimConfig;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_DefaultConfig( &lpTimConfig ) );
    TEST_ASSERT_EQUAL( LPTIM_PERIPH_1, lpTimConfig.PeriphId );
    TEST_ASSERT_EQUAL( LPTIM_CLK_SRC_LPTIM1_PCLK1, lpTimConfig.ClkSrc );
    TEST_ASSERT_EQUAL( LPTIM_MODE_TIMEBASE, lpTimConfig.Mode );
    TEST_ASSERT_EQUAL( LPTIM_START_CONTINUOUS, lpTimConfig.StartMode );
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_INACTIVE, lpTimConfig.Trigger.TriggerActive );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Get_DefaultConfig( LPTIM_NULL_PTR ) );
}


/**
 * \brief Verifies the nominal initialization of an instance.
 *
 * \note    Device errata bug AB#2436 (ES0392 2.17.1 "Device may remain stuck in LPTIM interrupt when entering
 *          Stop mode"): the instance is reset by the RCC before it is configured, LPTIM_CR.ENABLE is never cleared.
 *
 * \par Expected results
 * LpTim_Init() enables the kernel clock, resets the instance by one RCC reset pulse, writes LPTIM_CFGR (prescaler 1,
 * preload), enables the instance, writes LPTIM_ARR (4000 ticks - 1), registers the interrupt and leaves the
 * instance stopped.
 */
void Ut_LpTim_Init_Nominal_ReturnsOk( void )
{
    lpTim_FunctionState_t runState = LPTIM_FUNCTION_ACTIVE;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL_UINT32( UT_LPTIM_RESET_PULSE, utLpTim_ResetActiveCnt );
    TEST_ASSERT_EQUAL_UINT32( UT_LPTIM_RESET_PULSE, utLpTim_ResetInactiveCnt );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CFGR_PRELOAD, LPTIM1->CFGR );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CR_ENABLE, ( LPTIM1->CR & LPTIM_CR_ENABLE ) );
    TEST_ASSERT_EQUAL_UINT32( ( ( UT_LPTIM_CLK_HZ / UT_LPTIM_PERMILLE_BASE ) - 1u ), LPTIM1->ARR );
    TEST_ASSERT_NOT_NULL( utLpTim_IsrHandler );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_State( LPTIM_PERIPH_1, &runState ) );
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_INACTIVE, runState );
}


/**
 * \brief Verifies an LPTIM_NULL_PTR configuration pointer is rejected.
 *
 * \par Expected results
 * LpTim_Init( LPTIM_NULL_PTR ) returns LPTIM_REQUEST_ERROR without touching the RCC / NVIC modules.
 */
void Ut_LpTim_Init_NullConfig_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Init( LPTIM_NULL_PTR ) );
    TEST_ASSERT_EQUAL_UINT32( 0u, utLpTim_ResetActiveCnt );
}


/**
 * \brief Verifies an out-of-range trigger Polarity / Filter is rejected by LpTim_Init().
 *
 * \par Expected results
 * LpTim_Init() returns LPTIM_REQUEST_ERROR without touching the RCC module.
 */
void Ut_LpTim_Init_OutOfRangeTrigger_ReturnsError( void )
{
    lpTim_Config_t lpTimConfig;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_DefaultConfig( &lpTimConfig ) );
    lpTimConfig.Period         = UT_LPTIM_PERIOD_US;
    lpTimConfig.Trigger.Filter = LPTIM_FILTER_CNT;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Init( &lpTimConfig ) );
    TEST_ASSERT_EQUAL_UINT32( 0u, utLpTim_ResetActiveCnt );
}


/**
 * \brief Verifies a clock source of another instance is rejected.
 *
 * \par Expected results
 * LpTim_Init() of LPTIM1 with a clock source of LPTIM2 returns LPTIM_REQUEST_ERROR without touching the RCC module.
 */
void Ut_LpTim_Init_ClkSrcOfOtherInstance_ReturnsError( void )
{
    lpTim_Config_t lpTimConfig;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_DefaultConfig( &lpTimConfig ) );
    lpTimConfig.ClkSrc = LPTIM_CLK_SRC_LPTIM2_PCLK4;
    lpTimConfig.Period = UT_LPTIM_PERIOD_US;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Init( &lpTimConfig ) );
    TEST_ASSERT_EQUAL_UINT32( 0u, utLpTim_ResetActiveCnt );
}


/**
 * \brief Verifies the encoder mode is rejected on an instance without it.
 *
 * \par Expected results
 * LpTim_Init() in LPTIM_MODE_ENCODER of LPTIM3 (classic lines) / LPTIM4 (STM32H7R / STM32H7S) returns
 * LPTIM_REQUEST_ERROR without touching the RCC module.
 */
void Ut_LpTim_Init_EncoderOnInstanceWithout_ReturnsError( void )
{
    lpTim_Config_t lpTimConfig;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_DefaultConfig( &lpTimConfig ) );
    lpTimConfig.PeriphId = UT_LPTIM_NO_ENC_PERIPH;
    lpTimConfig.ClkSrc   = UT_LPTIM_NO_ENC_CLK_SRC;
    lpTimConfig.Mode     = LPTIM_MODE_ENCODER;
    lpTimConfig.Period   = UT_LPTIM_PERIOD_US;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Init( &lpTimConfig ) );
    TEST_ASSERT_EQUAL_UINT32( 0u, utLpTim_ResetActiveCnt );
}


/**
 * \brief Verifies a failed clock activation is reported and the instance is released.
 *
 * \par Expected results
 * LpTim_Init() returns LPTIM_REQUEST_ERROR when Rcc_Set_PeriphActive() fails; the instance is released (RCC reset,
 * Nvic_Set_PeriphIrq_Inactive(), Rcc_Set_PeriphInactive() of its clock source, no wake-up line).
 */
void Ut_LpTim_Init_RccClockFails_ReturnsError( void )
{
    lpTim_Config_t lpTimConfig;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_DefaultConfig( &lpTimConfig ) );
    lpTimConfig.Period = UT_LPTIM_PERIOD_US;

    Rcc_Set_PeriphActive_ExpectAndReturn( RCC_PERIPH_LPTIM1_PCLK1, RCC_REQUEST_ERROR );
    Nvic_Set_PeriphIrq_Inactive_ExpectAndReturn( NVIC_PERIPH_IRQ_LPTIM1, NVIC_REQUEST_OK );
    Rcc_Set_PeriphInactive_ExpectAndReturn( RCC_PERIPH_LPTIM1_PCLK1, RCC_REQUEST_OK );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Init( &lpTimConfig ) );
    TEST_ASSERT_EQUAL_UINT32( UT_LPTIM_RESET_PULSE, utLpTim_ResetActiveCnt );
}


/**
 * \brief Verifies a failed RCC reset of the restore fails the initialization.
 *
 * \par Expected results
 * LpTim_Init() returns LPTIM_REQUEST_ERROR when Rcc_Set_ResetActive() fails, LPTIM_CR.ENABLE stays clear and the
 * instance is released.
 */
void Ut_LpTim_Init_ResetFails_ReturnsError( void )
{
    lpTim_Config_t lpTimConfig;
    rcc_FreqHz_t   clkHz = UT_LPTIM_CLK_HZ;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_DefaultConfig( &lpTimConfig ) );
    lpTimConfig.Period    = UT_LPTIM_PERIOD_US;
    utLpTim_ResetRetState = RCC_REQUEST_ERROR;

    Rcc_Set_PeriphActive_ExpectAndReturn( RCC_PERIPH_LPTIM1_PCLK1, RCC_REQUEST_OK );
    Rcc_Get_PeriphClk_ExpectAndReturn( RCC_PERIPH_LPTIM1_PCLK1, LPTIM_NULL_PTR, RCC_REQUEST_OK );
    Rcc_Get_PeriphClk_IgnoreArg_periphClk();
    Rcc_Get_PeriphClk_ReturnThruPtr_periphClk( &clkHz );
    Nvic_Set_PeriphIrq_Inactive_ExpectAndReturn( NVIC_PERIPH_IRQ_LPTIM1, NVIC_REQUEST_OK );
    Rcc_Set_PeriphInactive_ExpectAndReturn( RCC_PERIPH_LPTIM1_PCLK1, RCC_REQUEST_OK );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Init( &lpTimConfig ) );
    TEST_ASSERT_EQUAL_HEX32( 0u, ( LPTIM1->CR & LPTIM_CR_ENABLE ) );
}


/**
 * \brief Verifies a clock source that runs in Stop mode enables the wake-up line of the instance.
 *
 * \par Expected results
 * LpTim_Init() of LPTIM1 on the LSE enables the direct EXTI line EXTI_LINE_LPTIM1; LpTim_Deinit() disables it and
 * releases the instance (RCC reset, interrupt inactive, clock released).
 */
void Ut_LpTim_Init_LseSource_EnablesWakeupLine( void )
{
    lpTim_Config_t lpTimConfig;
    rcc_FreqHz_t   clkHz = UT_LPTIM_CLK_HZ;

    TEST_ASSERT_EQUAL( REGMEM_REQUEST_OK, RegMem_Set_ModelActive( UtLpTim_HwModel_Confirm ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_DefaultConfig( &lpTimConfig ) );
    lpTimConfig.ClkSrc = LPTIM_CLK_SRC_LPTIM1_LSE;
    lpTimConfig.Period = UT_LPTIM_PERIOD_US;

    Rcc_Set_PeriphActive_ExpectAndReturn( RCC_PERIPH_LPTIM1_LSE, RCC_REQUEST_OK );
    Rcc_Get_PeriphClk_ExpectAndReturn( RCC_PERIPH_LPTIM1_LSE, LPTIM_NULL_PTR, RCC_REQUEST_OK );
    Rcc_Get_PeriphClk_IgnoreArg_periphClk();
    Rcc_Get_PeriphClk_ReturnThruPtr_periphClk( &clkHz );
    Exti_Set_LineActive_ExpectAndReturn( EXTI_LINE_LPTIM1, LPTIM_NULL_PTR, EXTI_REQUEST_OK );
    Exti_Set_LineActive_IgnoreArg_lineConfig();
    Nvic_Set_PeriphIrq_Handler_StubWithCallback( UtLpTim_NvicSetHandlerStub );
    Nvic_Set_PeriphIrq_Prio_ExpectAndReturn( NVIC_PERIPH_IRQ_LPTIM1, 0u, NVIC_REQUEST_OK );
    Nvic_Set_PeriphIrq_Active_ExpectAndReturn( NVIC_PERIPH_IRQ_LPTIM1, NVIC_REQUEST_OK );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Init( &lpTimConfig ) );

    Nvic_Set_PeriphIrq_Inactive_ExpectAndReturn( NVIC_PERIPH_IRQ_LPTIM1, NVIC_REQUEST_OK );
    Exti_Set_LineInactive_ExpectAndReturn( EXTI_LINE_LPTIM1, EXTI_REQUEST_OK );
    Rcc_Set_PeriphInactive_ExpectAndReturn( RCC_PERIPH_LPTIM1_LSE, RCC_REQUEST_OK );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Deinit( LPTIM_PERIPH_1 ) );
    TEST_ASSERT_EQUAL_UINT32( ( UT_LPTIM_RESET_PULSE + UT_LPTIM_RESET_PULSE ), utLpTim_ResetActiveCnt );
}


/**
 * \brief Verifies the deinitialization of an instance that is not initialized.
 *
 * \par Expected results
 * LpTim_Deinit() returns LPTIM_REQUEST_OK without a call of the RCC / NVIC / EXTI modules (another instance using
 * the default clock source is not released); an invalid instance returns LPTIM_REQUEST_ERROR.
 */
void Ut_LpTim_Deinit_NotInitialized_TouchesNothing( void )
{
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Deinit( LPTIM_PERIPH_2 ) );
    TEST_ASSERT_EQUAL_UINT32( 0u, utLpTim_ResetActiveCnt );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Deinit( LPTIM_PERIPH_CNT ) );
}


/**
 * \brief Verifies the period is changed and the write is confirmed.
 *
 * \par Expected results
 * LpTim_Set_Period() returns LPTIM_REQUEST_OK and LpTim_Get_Period() reads back the requested period.
 */
void Ut_LpTim_Set_Period_ConfirmedWrite_ReturnsOk( void )
{
    lpTim_Period_us_t readPeriod = 0u;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Period( LPTIM_PERIPH_1, UT_LPTIM_PERIOD_SHORT_US ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_Period( LPTIM_PERIPH_1, &readPeriod ) );
    TEST_ASSERT_UINT32_WITHIN( 1u, UT_LPTIM_PERIOD_SHORT_US, readPeriod );
}


/**
 * \brief Verifies the period change keeps the prescaler chosen by LpTim_Init().
 *
 * \par Expected results
 * After LpTim_Init() with a long period (prescaler 8 at the 4 MHz kernel clock), LpTim_Set_Period() with a shorter
 * period returns LPTIM_REQUEST_OK and LpTim_Get_Period() reads back the requested period.
 */
void Ut_LpTim_Set_Period_FixedPrescaler_ReadsBackRequestedPeriod( void )
{
    lpTim_Period_us_t readPeriod = 0u;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_LONG_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Period( LPTIM_PERIPH_1, UT_LPTIM_PERIOD_SHORT_US ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_Period( LPTIM_PERIPH_1, &readPeriod ) );
    TEST_ASSERT_UINT32_WITHIN( 1u, UT_LPTIM_PERIOD_SHORT_US, readPeriod );
}


/**
 * \brief Verifies a period which does not fit the prescaler fixed by LpTim_Init() is rejected.
 *
 * \par Expected results
 * LpTim_Set_Period() with a period beyond the 16-bit counter at prescaler 1 returns LPTIM_REQUEST_ERROR and the
 * period is unchanged.
 */
void Ut_LpTim_Set_Period_BeyondFixedPrescaler_ReturnsError( void )
{
    lpTim_Period_us_t readPeriod = 0u;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_Period( LPTIM_PERIPH_1, UT_LPTIM_PERIOD_TOO_LONG_US ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_Period( LPTIM_PERIPH_1, &readPeriod ) );
    TEST_ASSERT_UINT32_WITHIN( 1u, UT_LPTIM_PERIOD_US, readPeriod );
}


/**
 * \brief Verifies a period change on a non-initialized instance is rejected.
 *
 * \par Expected results
 * LpTim_Set_Period() returns LPTIM_REQUEST_ERROR without touching any register.
 */
void Ut_LpTim_Set_Period_NotInitialized_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_Period( LPTIM_PERIPH_1, UT_LPTIM_PERIOD_US ) );
}


/**
 * \brief Verifies the counter is read back correctly when two consecutive reads agree.
 *
 * \par Expected results
 * LpTim_Get_Counter() returns LPTIM_REQUEST_OK and the preset counter value.
 */
void Ut_LpTim_Get_Counter_TwoReadsAgree_ReturnsOk( void )
{
    lpTim_Counter_t counter = 0u;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    LPTIM1->CNT = UT_LPTIM_COUNTER_PRESET;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_Counter( LPTIM_PERIPH_1, &counter ) );
    TEST_ASSERT_EQUAL( UT_LPTIM_COUNTER_PRESET, counter );
}


/**
 * \brief Verifies the continuous start mode sets CR.CNTSTRT and the running state.
 *
 * \par Expected results
 * LpTim_Set_Start() returns LPTIM_REQUEST_OK, CR.CNTSTRT is set, LpTim_Get_State() reports LPTIM_FUNCTION_ACTIVE;
 * a second start is rejected.
 */
void Ut_LpTim_Set_Start_Continuous_SetsRunning( void )
{
    lpTim_FunctionState_t runState = LPTIM_FUNCTION_INACTIVE;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );
    TEST_ASSERT_EQUAL( LPTIM_CR_CNTSTRT, ( LPTIM1->CR & LPTIM_CR_CNTSTRT ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_State( LPTIM_PERIPH_1, &runState ) );
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_ACTIVE, runState );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );
}


/**
 * \brief Verifies the stop of a running instance by the RCC reset and the restore of its configuration.
 *
 * \note    Device errata bug AB#2436 (ES0392 2.17.1, ES0596 2.12.1 "Device may remain stuck in LPTIM interrupt
 *          when entering Stop mode"): the instance is not disabled by clearing LPTIM_CR.ENABLE but by the reset of
 *          the RCC, its configuration is written again.
 *
 * \par Expected results
 * LpTim_Set_Stop() returns LPTIM_REQUEST_OK after one more RCC reset pulse, LPTIM_CR.ENABLE is set, LPTIM_CFGR and
 * LPTIM_ARR keep their values, the instance reports LPTIM_FUNCTION_INACTIVE and starts again.
 */
void Ut_LpTim_Set_Stop_ResetsByRccAndRestores( void )
{
    lpTim_FunctionState_t runState   = LPTIM_FUNCTION_ACTIVE;
    uint32_t              cfgrBefore = 0u;
    uint32_t              arrBefore  = 0u;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    cfgrBefore = LPTIM1->CFGR;
    arrBefore  = LPTIM1->ARR;
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Stop( LPTIM_PERIPH_1 ) );
    TEST_ASSERT_EQUAL_UINT32( ( UT_LPTIM_RESET_PULSE + UT_LPTIM_RESET_PULSE ), utLpTim_ResetActiveCnt );
    TEST_ASSERT_EQUAL_UINT32( ( UT_LPTIM_RESET_PULSE + UT_LPTIM_RESET_PULSE ), utLpTim_ResetInactiveCnt );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CR_ENABLE, ( LPTIM1->CR & LPTIM_CR_ENABLE ) );
    TEST_ASSERT_EQUAL_HEX32( cfgrBefore, LPTIM1->CFGR );
    TEST_ASSERT_EQUAL_UINT32( arrBefore, LPTIM1->ARR );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_State( LPTIM_PERIPH_1, &runState ) );
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_INACTIVE, runState );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );
}


/**
 * \brief Verifies the PWM configuration of the channel 1.
 *
 * \par Expected results
 * STM32H7R / STM32H7S LPTIM1: LPTIM_CCMR1.CC1SEL is 0 (output) and CC1E is set. Older LPTIM: the single output is
 * configured through LPTIM_CFGR (WAVPOL clear for the high polarity, WAVE clear); the call returns
 * LPTIM_REQUEST_OK and the instance is restored (one more RCC reset pulse).
 */
void Ut_LpTim_Set_ChannelConfig_Pwm_ConfiguresOutput( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       UtLpTim_ConfigChannel( LPTIM_PERIPH_1,
                                              LPTIM_CHANNEL_1,
                                              LPTIM_CHANNEL_PWM,
                                              LPTIM_POLARITY_HIGH ) );
    TEST_ASSERT_EQUAL_UINT32( ( UT_LPTIM_RESET_PULSE + UT_LPTIM_RESET_PULSE ), utLpTim_ResetActiveCnt );
#if defined(STM32H7RS)
    TEST_ASSERT_EQUAL_HEX32( 0u, ( LPTIM1->CCMR1 & LPTIM_CCMR1_CC1SEL ) );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CCMR1_CC1E, ( LPTIM1->CCMR1 & LPTIM_CCMR1_CC1E ) );
#else
    TEST_ASSERT_EQUAL_HEX32( 0u, ( LPTIM1->CFGR & ( LPTIM_CFGR_WAVPOL | LPTIM_CFGR_WAVE ) ) );
#endif /* STM32H7RS */
}


/**
 * \brief Verifies the low polarity of the single output sets LPTIM_CFGR.WAVPOL.
 *
 * \par Expected results
 * On the instance with the single output (LPTIM1 of the classic lines, LPTIM4 of STM32H7R / STM32H7S) the channel
 * 1 PWM with the low polarity returns LPTIM_REQUEST_OK and sets LPTIM_CFGR.WAVPOL.
 */
void Ut_LpTim_Set_ChannelConfig_SingleOutputLow_SetsWavpol( void )
{
    UtLpTim_InitSingleOutput();

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       UtLpTim_ConfigChannel( UT_LPTIM_SINGLE_PERIPH,
                                              LPTIM_CHANNEL_1,
                                              LPTIM_CHANNEL_PWM,
                                              LPTIM_POLARITY_LOW ) );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CFGR_WAVPOL, ( UT_LPTIM_SINGLE_INSTANCE->CFGR & LPTIM_CFGR_WAVPOL ) );
}


/**
 * \brief Verifies the single output rejects the channel 2 and the input capture.
 *
 * \par Expected results
 * On the instance with the single output LpTim_Set_ChannelConfig() returns LPTIM_REQUEST_ERROR for the channel 2
 * and for the input capture of the channel 1, LpTim_Get_Capture() returns LPTIM_REQUEST_ERROR.
 */
void Ut_LpTim_Set_ChannelConfig_SingleOutput_RejectsChannel2AndCapture( void )
{
    lpTim_Counter_t capture = 0u;

    UtLpTim_InitSingleOutput();

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       UtLpTim_ConfigChannel( UT_LPTIM_SINGLE_PERIPH,
                                              LPTIM_CHANNEL_2,
                                              LPTIM_CHANNEL_PWM,
                                              LPTIM_POLARITY_HIGH ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       UtLpTim_ConfigChannel( UT_LPTIM_SINGLE_PERIPH,
                                              LPTIM_CHANNEL_1,
                                              LPTIM_CHANNEL_INPUT_CAPTURE,
                                              LPTIM_POLARITY_HIGH ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Get_Capture( UT_LPTIM_SINGLE_PERIPH, LPTIM_CHANNEL_1, &capture ) );
}


/**
 * \brief Verifies an invalid channel identification is rejected.
 *
 * \par Expected results
 * LpTim_Set_ChannelConfig() returns LPTIM_REQUEST_ERROR for LPTIM_CHANNEL_CNT.
 */
void Ut_LpTim_Set_ChannelConfig_InvalidChannel_ReturnsError( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       UtLpTim_ConfigChannel( LPTIM_PERIPH_1,
                                              LPTIM_CHANNEL_CNT,
                                              LPTIM_CHANNEL_PWM,
                                              LPTIM_POLARITY_HIGH ) );
}


/**
 * \brief Verifies LpTim_Set_ChannelConfig() is rejected while the instance is running.
 *
 * \par Expected results
 * LpTim_Set_ChannelConfig() returns LPTIM_REQUEST_ERROR once the instance was started (the configuration is
 * written by the reset and restore of a stopped instance).
 */
void Ut_LpTim_Set_ChannelConfig_Running_ReturnsError( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       UtLpTim_ConfigChannel( LPTIM_PERIPH_1,
                                              LPTIM_CHANNEL_1,
                                              LPTIM_CHANNEL_PWM,
                                              LPTIM_POLARITY_HIGH ) );
}


/**
 * \brief Verifies the PWM duty cycle of the channel 1 of LPTIM1.
 *
 * \par Expected results
 * STM32H7R / STM32H7S (channel): LPTIM_CCR1 = 25 % of (ARR + 1). Older LPTIM (single output, set while
 * CNT > CMP): LPTIM_CMP = ARR - 25 % of (ARR + 1).
 */
void Ut_LpTim_Set_PwmDuty_Nominal_WritesCompare( void )
{
    uint32_t arrValue    = 0u;
    uint32_t activeSteps = 0u;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       UtLpTim_ConfigChannel( LPTIM_PERIPH_1,
                                              LPTIM_CHANNEL_1,
                                              LPTIM_CHANNEL_PWM,
                                              LPTIM_POLARITY_HIGH ) );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_PwmDuty( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, UT_LPTIM_DUTY_PERMILLE ) );

    arrValue    = LPTIM1->ARR;
    activeSteps = ( ( arrValue + 1u ) * UT_LPTIM_DUTY_PERMILLE ) / UT_LPTIM_PERMILLE_BASE;
#if defined(STM32H7RS)
    TEST_ASSERT_EQUAL_UINT32( activeSteps, UT_LPTIM_CCR1( LPTIM1 ) );
#else
    TEST_ASSERT_EQUAL_UINT32( ( arrValue - activeSteps ), UT_LPTIM_CCR1( LPTIM1 ) );
#endif /* STM32H7RS */
}


/**
 * \brief Verifies the PWM limits of the single output.
 *
 * \note    Device errata bug AB#2436 (ES0392 2.17.3 "LPTIM events and PWM output are delayed by one kernel clock
 *          cycle"): no 0 % / 100 % PWM; with LPTIM_CMP < LPTIM_ARR the active part is limited to 1 .. ARR steps.
 *
 * \par Expected results
 * On the instance with the single output the duty 0 gives LPTIM_CMP = ARR - 1 (one active step) and the duty
 * 1000 gives LPTIM_CMP = 0 (ARR active steps); both requests return LPTIM_REQUEST_OK.
 */
void Ut_LpTim_Set_PwmDuty_SingleOutputLimits_KeepOneStep( void )
{
    uint32_t arrValue = 0u;

    UtLpTim_InitSingleOutput();
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       UtLpTim_ConfigChannel( UT_LPTIM_SINGLE_PERIPH,
                                              LPTIM_CHANNEL_1,
                                              LPTIM_CHANNEL_PWM,
                                              LPTIM_POLARITY_HIGH ) );
    arrValue = UT_LPTIM_SINGLE_INSTANCE->ARR;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       LpTim_Set_PwmDuty( UT_LPTIM_SINGLE_PERIPH, LPTIM_CHANNEL_1, UT_LPTIM_DUTY_MIN ) );
    TEST_ASSERT_EQUAL_UINT32( ( arrValue - 1u ), UT_LPTIM_CCR1( UT_LPTIM_SINGLE_INSTANCE ) );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       LpTim_Set_PwmDuty( UT_LPTIM_SINGLE_PERIPH, LPTIM_CHANNEL_1, UT_LPTIM_DUTY_MAX ) );
    TEST_ASSERT_EQUAL_UINT32( 0u, UT_LPTIM_CCR1( UT_LPTIM_SINGLE_INSTANCE ) );
}


/**
 * \brief Verifies LpTim_Set_PwmDuty() needs a channel in the PWM mode.
 *
 * \par Expected results
 * LpTim_Set_PwmDuty() returns LPTIM_REQUEST_ERROR for a channel that is not configured and for a duty above 1000.
 */
void Ut_LpTim_Set_PwmDuty_NotPwmOrOutOfRange_ReturnsError( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       LpTim_Set_PwmDuty( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, UT_LPTIM_DUTY_PERMILLE ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       UtLpTim_ConfigChannel( LPTIM_PERIPH_1,
                                              LPTIM_CHANNEL_1,
                                              LPTIM_CHANNEL_PWM,
                                              LPTIM_POLARITY_HIGH ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       LpTim_Set_PwmDuty( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, ( UT_LPTIM_DUTY_MAX + 1u ) ) );
}


/**
 * \brief Verifies LpTim_Get_Capture() on an input capture channel.
 *
 * \par Expected results
 * STM32H7R / STM32H7S LPTIM1: LpTim_Get_Capture() returns LPTIM_REQUEST_ERROR while the channel is not an input
 * capture, then LPTIM_REQUEST_OK and the preset LPTIM_CCR1 value. Classic lines: the input capture is rejected (no
 * channels), the test is ignored there.
 */
void Ut_LpTim_Get_Capture_Nominal_ReadsCcr1( void )
{
#if defined(STM32H7RS)
    lpTim_Counter_t capture = 0u;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Get_Capture( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, &capture ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       UtLpTim_ConfigChannel( LPTIM_PERIPH_1,
                                              LPTIM_CHANNEL_1,
                                              LPTIM_CHANNEL_INPUT_CAPTURE,
                                              LPTIM_POLARITY_HIGH ) );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CCMR1_CC1SEL, ( LPTIM1->CCMR1 & LPTIM_CCMR1_CC1SEL ) );

    LPTIM1->CCR1 = UT_LPTIM_COUNTER_PRESET;
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_Capture( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, &capture ) );
    TEST_ASSERT_EQUAL( UT_LPTIM_COUNTER_PRESET, capture );
#else
    TEST_IGNORE_MESSAGE( UT_LPTIM_NO_CHANNELS_MSG );
#endif /* STM32H7RS */
}


/**
 * \brief Verifies the poll mode direction update of LpTim_Task().
 *
 * \par Expected results
 * Without an enabled interrupt LpTim_Task() reads LPTIM_DIRECTION_DOWN after ISR.DOWN is preset and clears the flag
 * through LPTIM_ICR.
 */
void Ut_LpTim_Task_PollMode_UpdatesDirection( void )
{
    lpTim_Direction_t direction = LPTIM_DIRECTION_UP;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    LPTIM1->ISR |= LPTIM_ISR_DOWN;

    LpTim_Task();

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_EncoderDirection( LPTIM_PERIPH_1, &direction ) );
    TEST_ASSERT_EQUAL( LPTIM_DIRECTION_DOWN, direction );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_ISR_DOWN, ( LPTIM1->ICR & LPTIM_ISR_DOWN ) );
}


/**
 * \brief Verifies LpTim_Task() leaves the flags of an instance in the interrupt mode.
 *
 * \note    Device errata bug AB#2436 (ES0392 2.17.2 "Device may remain stuck in LPTIM interrupt when clearing event
 *          flag"): no flag is cleared outside the interrupt routine while an interrupt of the instance is enabled.
 *
 * \par Expected results
 * With the update interrupt enabled LpTim_Task() neither changes the direction after ISR.DOWN is preset nor writes
 * LPTIM_ICR.DOWN.
 */
void Ut_LpTim_Task_InterruptMode_LeavesFlags( void )
{
    lpTim_Direction_t direction = LPTIM_DIRECTION_DOWN;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_IrqActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    LPTIM1->ISR |= LPTIM_ISR_DOWN;

    LpTim_Task();

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_EncoderDirection( LPTIM_PERIPH_1, &direction ) );
    TEST_ASSERT_EQUAL( LPTIM_DIRECTION_UP, direction );
    TEST_ASSERT_EQUAL_HEX32( 0u, ( LPTIM1->ICR & LPTIM_ISR_DOWN ) );
}


/**
 * \brief Verifies enabling the update event.
 *
 * \par Expected results
 * LpTim_Set_IrqActive( LPTIM_EVENT_UPDATE ) returns LPTIM_REQUEST_OK and sets LPTIM_DIER.UEIE (STM32H7R /
 * STM32H7S, written with the confirmation, no reset) or LPTIM_IER.ARRMIE (older LPTIM, written by the reset and
 * restore of the stopped instance: one more RCC reset pulse).
 */
void Ut_LpTim_Set_IrqActive_Update_SetsEnableBit( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_IrqActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_EQUAL_HEX32( UT_LPTIM_IRQ_UPDATE, ( UT_LPTIM_DIER( LPTIM1 ) & UT_LPTIM_IRQ_UPDATE ) );
#if defined(STM32H7RS)
    TEST_ASSERT_EQUAL_UINT32( UT_LPTIM_RESET_PULSE, utLpTim_ResetActiveCnt );
#else
    TEST_ASSERT_EQUAL_UINT32( ( UT_LPTIM_RESET_PULSE + UT_LPTIM_RESET_PULSE ), utLpTim_ResetActiveCnt );
#endif /* STM32H7RS */

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_IrqInactive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_EQUAL_HEX32( 0u, ( UT_LPTIM_DIER( LPTIM1 ) & UT_LPTIM_IRQ_UPDATE ) );
}


/**
 * \brief Verifies the change of an event on a running instance.
 *
 * \par Expected results
 * STM32H7R / STM32H7S: LpTim_Set_IrqActive() of a running instance returns LPTIM_REQUEST_OK (LPTIM_DIER written
 * while enabled). Older LPTIM: LPTIM_IER can be written only with the instance disabled, the request returns
 * LPTIM_REQUEST_ERROR and LPTIM_IER is unchanged.
 */
void Ut_LpTim_Set_IrqActive_Running_DependsOnVariant( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );

#if defined(STM32H7RS)
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_IrqActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_EQUAL_HEX32( UT_LPTIM_IRQ_UPDATE, ( UT_LPTIM_DIER( LPTIM1 ) & UT_LPTIM_IRQ_UPDATE ) );
#else
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_IrqActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_EQUAL_HEX32( 0u, UT_LPTIM_DIER( LPTIM1 ) );
#endif /* STM32H7RS */
}


/**
 * \brief Verifies the events an instance does not have are rejected.
 *
 * \par Expected results
 * On the instance with the single output LpTim_Set_IrqActive() returns LPTIM_REQUEST_ERROR for the compare 2, the
 * capture 1 and the over-capture 1 events; on an instance without the encoder mode for the direction events.
 */
void Ut_LpTim_Set_IrqActive_EventNotAvailable_ReturnsError( void )
{
    UtLpTim_InitSingleOutput();

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_IrqActive( UT_LPTIM_SINGLE_PERIPH, LPTIM_EVENT_COMPARE_2 ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_IrqActive( UT_LPTIM_SINGLE_PERIPH, LPTIM_EVENT_CAPTURE_1 ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_IrqActive( UT_LPTIM_SINGLE_PERIPH, LPTIM_EVENT_OVERCAPTURE_1 ) );

    UtLpTim_InitInstance( UT_LPTIM_NO_ENC_PERIPH,
                          UT_LPTIM_NO_ENC_CLK_SRC,
                          UT_LPTIM_NO_ENC_IRQ,
                          LPTIM_MODE_TIMEBASE,
                          UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_IrqActive( UT_LPTIM_NO_ENC_PERIPH, LPTIM_EVENT_DIRECTION_UP ) );
}


/**
 * \brief Verifies the interrupt dispatch of an instance.
 *
 * \note    Device errata bug AB#2436 (ES0392 2.17.2 "Device may remain stuck in LPTIM interrupt when clearing event
 *          flag"): the interrupt routine clears only the flags of the enabled events.
 *
 * \par Expected results
 * With the update event enabled and its callback registered, the interrupt handler calls the callback once with
 * the update flag and the trigger flag pending, writes the update flag to LPTIM_ICR, does not write the trigger
 * flag (event not enabled) and ends with one DSB instruction.
 */
void Ut_LpTim_Isr_EnabledEvent_CallsCallbackAndClearsOnlyItsFlag( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       LpTim_Set_IrqCallback( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE, UtLpTim_Callback ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_IrqActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_NOT_NULL( utLpTim_IsrHandler );

    LPTIM1->ICR  = 0u;
    LPTIM1->ISR |= ( UT_LPTIM_ISR_UPDATE | LPTIM_ISR_EXTTRIG );
    CmsisHost_Reset();
    utLpTim_IsrHandler();

    TEST_ASSERT_EQUAL_UINT32( 1u, utLpTim_CallbackCnt );
    TEST_ASSERT_EQUAL_HEX32( UT_LPTIM_ISR_UPDATE, ( LPTIM1->ICR & UT_LPTIM_ISR_UPDATE ) );
    TEST_ASSERT_EQUAL_HEX32( 0u, ( LPTIM1->ICR & LPTIM_ISR_EXTTRIG ) );
    TEST_ASSERT_EQUAL_UINT32( UT_LPTIM_ISR_DSB_CNT, CmsisHost_Get_InstrCnt( CMSISHOST_INSTR_DSB ) );
}


/**
 * \brief Verifies the callback of an event is registered and used by LpTim_Set_Timeout().
 *
 * \par Expected results
 * LpTim_Set_Timeout() enables the update event and starts the instance in the single mode (CR.SNGSTRT set); the
 * callback is not called by the request itself.
 */
void Ut_LpTim_Set_Timeout_Nominal_StartsSingle( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Timeout( LPTIM_PERIPH_1, UT_LPTIM_TIMEOUT_US, UtLpTim_Callback ) );
    TEST_ASSERT_EQUAL_HEX32( UT_LPTIM_IRQ_UPDATE, ( UT_LPTIM_DIER( LPTIM1 ) & UT_LPTIM_IRQ_UPDATE ) );
    TEST_ASSERT_EQUAL( LPTIM_CR_SNGSTRT, ( LPTIM1->CR & LPTIM_CR_SNGSTRT ) );
    TEST_ASSERT_EQUAL( 0u, utLpTim_CallbackCnt );
}


/**
 * \brief Verifies the repetition counter.
 *
 * \par Expected results
 * STM32H7R / STM32H7S: LpTim_Set_Repetition() returns LPTIM_REQUEST_OK and LPTIM_RCR holds the value. Older
 * LPTIM: no repetition counter, LPTIM_REQUEST_ERROR.
 */
void Ut_LpTim_Set_Repetition_DependsOnVariant( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

#if defined(STM32H7RS)
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Repetition( LPTIM_PERIPH_1, UT_LPTIM_REPETITION ) );
    TEST_ASSERT_EQUAL_UINT32( UT_LPTIM_REPETITION, LPTIM1->RCR );
#else
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_Repetition( LPTIM_PERIPH_1, UT_LPTIM_REPETITION ) );
#endif /* STM32H7RS */
}


/**
 * \brief Verifies the DMA requests.
 *
 * \par Expected results
 * STM32H7R / STM32H7S LPTIM1: LpTim_Set_DmaRequestActive( LPTIM_EVENT_UPDATE ) sets LPTIM_DIER.UEDE and the
 * inactive request clears it, the trigger event has no DMA request; LPTIM4 (single output) has none. Older LPTIM:
 * no DMA request, LPTIM_REQUEST_ERROR.
 */
void Ut_LpTim_Set_DmaRequestActive_DependsOnVariant( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

#if defined(STM32H7RS)
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_DmaRequestActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_DIER_UEDE, ( LPTIM1->DIER & LPTIM_DIER_UEDE ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_DmaRequestInactive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_EQUAL_HEX32( 0u, ( LPTIM1->DIER & LPTIM_DIER_UEDE ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_DmaRequestActive( LPTIM_PERIPH_1, LPTIM_EVENT_TRIGGER ) );

    UtLpTim_InitSingleOutput();
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_DmaRequestActive( UT_LPTIM_SINGLE_PERIPH, LPTIM_EVENT_UPDATE ) );
#else
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_DmaRequestActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_DmaRequestInactive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
#endif /* STM32H7RS */
}


/**
 * \brief Verifies an output pin is decoded and passed to Gpio_Init().
 *
 * \par Expected results
 * LpTim_InitOutputGpio( LPTIM_OUT_PIN_LPTIM1_CH1_PD13 ) returns LPTIM_REQUEST_OK.
 */
void Ut_LpTim_InitOutputGpio_Nominal_CallsGpioInit( void )
{
    Gpio_Init_ExpectAnyArgsAndReturn( GPIO_REQUEST_OK );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_InitOutputGpio( LPTIM_OUT_PIN_LPTIM1_CH1_PD13 ) );
}


/**
 * \brief Verifies an input pin is decoded and passed to Gpio_Init().
 *
 * \par Expected results
 * LpTim_InitInputGpio( LPTIM_IN_PIN_LPTIM1_CH1_PD12 ) returns LPTIM_REQUEST_OK, a failed Gpio_Init() returns
 * LPTIM_REQUEST_ERROR.
 */
void Ut_LpTim_InitInputGpio_Nominal_CallsGpioInit( void )
{
    Gpio_Init_ExpectAnyArgsAndReturn( GPIO_REQUEST_OK );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_InitInputGpio( LPTIM_IN_PIN_LPTIM1_CH1_PD12 ) );

    Gpio_Init_ExpectAnyArgsAndReturn( GPIO_REQUEST_ERROR );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_InitInputGpio( LPTIM_IN_PIN_LPTIM1_CH1_PD12 ) );
}


/**
 * \brief Verifies a trigger pin is decoded and passed to Gpio_Init().
 *
 * \par Expected results
 * LpTim_InitTriggerGpio( LPTIM_TRIG_PIN_LPTIM1_PE0 ) returns LPTIM_REQUEST_OK.
 */
void Ut_LpTim_InitTriggerGpio_Nominal_CallsGpioInit( void )
{
    Gpio_Init_ExpectAnyArgsAndReturn( GPIO_REQUEST_OK );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_InitTriggerGpio( LPTIM_TRIG_PIN_LPTIM1_PE0 ) );
}


/**
 * \brief Verifies an external clock pin is decoded and passed to Gpio_Init().
 *
 * \par Expected results
 * LpTim_InitExtClkGpio( LPTIM_EXTCLK_PIN_LPTIM1_PD12 ) returns LPTIM_REQUEST_OK.
 */
void Ut_LpTim_InitExtClkGpio_Nominal_CallsGpioInit( void )
{
    Gpio_Init_ExpectAnyArgsAndReturn( GPIO_REQUEST_OK );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_InitExtClkGpio( LPTIM_EXTCLK_PIN_LPTIM1_PD12 ) );
}


/**
 * \brief Verifies LpTim_Get_State() is rejected on a non-initialized instance.
 *
 * \par Expected results
 * LpTim_Get_State() returns LPTIM_REQUEST_ERROR, matching every other getter of the module.
 */
void Ut_LpTim_Get_State_NotInitialized_ReturnsError( void )
{
    lpTim_FunctionState_t runState = LPTIM_FUNCTION_ACTIVE;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Get_State( LPTIM_PERIPH_1, &runState ) );
}


/**
 * \brief Verifies the nominal external trigger configuration sets CFGR.TRIGEN.
 *
 * \par Expected results
 * LpTim_Set_Trigger() returns LPTIM_REQUEST_OK, CFGR.TRIGEN selects the rising edge, CFGR.TRGFLT the filter.
 */
void Ut_LpTim_Set_Trigger_Nominal_SetsCfgr( void )
{
    lpTim_TriggerConfig_t triggerConfig;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

    triggerConfig.TriggerActive = LPTIM_FUNCTION_ACTIVE;
    triggerConfig.Polarity      = LPTIM_POLARITY_HIGH;
    triggerConfig.Filter        = LPTIM_FILTER_4_CLOCKS;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Trigger( LPTIM_PERIPH_1, &triggerConfig ) );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CFGR_TRIGEN_0, ( LPTIM1->CFGR & LPTIM_CFGR_TRIGEN ) );
    TEST_ASSERT_EQUAL_HEX32( ( (uint32_t)LPTIM_FILTER_4_CLOCKS << LPTIM_CFGR_TRGFLT_Pos ),
                             ( LPTIM1->CFGR & LPTIM_CFGR_TRGFLT ) );
}


/**
 * \brief Verifies LpTim_Set_Trigger() rejects an out-of-range polarity / filter value.
 *
 * \par Expected results
 * LpTim_Set_Trigger() returns LPTIM_REQUEST_ERROR and does not touch CFGR for either an out-of-range Polarity or an
 * out-of-range Filter.
 */
void Ut_LpTim_Set_Trigger_OutOfRangeValue_ReturnsError( void )
{
    lpTim_TriggerConfig_t triggerConfig;
    uint32_t              cfgrBefore = 0u;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    cfgrBefore = LPTIM1->CFGR;

    triggerConfig.TriggerActive = LPTIM_FUNCTION_ACTIVE;
    triggerConfig.Polarity      = LPTIM_POLARITY_CNT;
    triggerConfig.Filter        = LPTIM_FILTER_NONE;
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_Trigger( LPTIM_PERIPH_1, &triggerConfig ) );
    TEST_ASSERT_EQUAL_HEX32( cfgrBefore, LPTIM1->CFGR );

    triggerConfig.Polarity = LPTIM_POLARITY_HIGH;
    triggerConfig.Filter   = LPTIM_FILTER_CNT;
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_Trigger( LPTIM_PERIPH_1, &triggerConfig ) );
    TEST_ASSERT_EQUAL_HEX32( cfgrBefore, LPTIM1->CFGR );
}


/**
 * \brief Verifies LpTim_Set_Trigger() is rejected while the instance is running.
 *
 * \par Expected results
 * LpTim_Set_Trigger() returns LPTIM_REQUEST_ERROR once the instance was started (CFGR is written by the reset and
 * restore of a stopped instance).
 */
void Ut_LpTim_Set_Trigger_Running_ReturnsError( void )
{
    lpTim_TriggerConfig_t triggerConfig;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );

    triggerConfig.TriggerActive = LPTIM_FUNCTION_ACTIVE;
    triggerConfig.Polarity      = LPTIM_POLARITY_HIGH;
    triggerConfig.Filter        = LPTIM_FILTER_NONE;
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_Trigger( LPTIM_PERIPH_1, &triggerConfig ) );
}


/**
 * \brief Verifies LpTim_Set_InputFilter() of the channel 1.
 *
 * \par Expected results
 * STM32H7R / STM32H7S LPTIM1: LPTIM_REQUEST_OK and LPTIM_CCMR1.IC1F holds the filter; a running instance is
 * rejected. Older LPTIM: no channel input, LPTIM_REQUEST_ERROR.
 */
void Ut_LpTim_Set_InputFilter_Channel1_DependsOnVariant( void )
{
    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );

#if defined(STM32H7RS)
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       LpTim_Set_InputFilter( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, LPTIM_FILTER_4_CLOCKS ) );
    TEST_ASSERT_EQUAL_HEX32( ( (uint32_t)LPTIM_FILTER_4_CLOCKS << LPTIM_CCMR1_IC1F_Pos ),
                             ( LPTIM1->CCMR1 & LPTIM_CCMR1_IC1F ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       LpTim_Set_InputFilter( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, LPTIM_FILTER_NONE ) );
#else
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       LpTim_Set_InputFilter( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, LPTIM_FILTER_4_CLOCKS ) );
#endif /* STM32H7RS */
}


/**
 * \brief Verifies the nominal encoder mode configuration.
 *
 * \par Expected results
 * LpTim_Init() of LPTIM1 in LPTIM_MODE_ENCODER sets CFGR.ENC; LpTim_Set_EncoderConfig() with the falling edge and
 * the 4-clock filter returns LPTIM_REQUEST_OK and writes CFGR.CKPOL = 01 (encoder sub-mode 2) and CFGR.CKFLT.
 */
void Ut_LpTim_Set_EncoderConfig_Nominal_SetsCkpolCkflt( void )
{
    lpTim_EncoderConfig_t encoderConfig;

    UtLpTim_InitInstance( LPTIM_PERIPH_1,
                          LPTIM_CLK_SRC_LPTIM1_PCLK1,
                          NVIC_PERIPH_IRQ_LPTIM1,
                          LPTIM_MODE_ENCODER,
                          UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CFGR_ENC, ( LPTIM1->CFGR & LPTIM_CFGR_ENC ) );

    encoderConfig.Polarity    = LPTIM_POLARITY_LOW;
    encoderConfig.InputFilter = LPTIM_FILTER_4_CLOCKS;
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_EncoderConfig( LPTIM_PERIPH_1, &encoderConfig ) );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CFGR_CKPOL_0, ( LPTIM1->CFGR & LPTIM_CFGR_CKPOL ) );
    TEST_ASSERT_EQUAL_HEX32( ( (uint32_t)LPTIM_FILTER_4_CLOCKS << LPTIM_CFGR_CKFLT_Pos ),
                             ( LPTIM1->CFGR & LPTIM_CFGR_CKFLT ) );
    TEST_ASSERT_EQUAL_HEX32( LPTIM_CFGR_ENC, ( LPTIM1->CFGR & LPTIM_CFGR_ENC ) );
}


/**
 * \brief Verifies LpTim_Set_EncoderConfig() is rejected while the instance is running and outside the encoder mode.
 *
 * \par Expected results
 * LpTim_Set_EncoderConfig() returns LPTIM_REQUEST_ERROR on an instance in the time base mode and on a running
 * instance in the encoder mode.
 */
void Ut_LpTim_Set_EncoderConfig_RunningOrNotEncoder_ReturnsError( void )
{
    lpTim_EncoderConfig_t encoderConfig;

    encoderConfig.Polarity    = LPTIM_POLARITY_HIGH;
    encoderConfig.InputFilter = LPTIM_FILTER_NONE;

    UtLpTim_InitNominal( UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_EncoderConfig( LPTIM_PERIPH_1, &encoderConfig ) );
    Nvic_Set_PeriphIrq_Inactive_IgnoreAndReturn( NVIC_REQUEST_OK );
    Rcc_Set_PeriphInactive_IgnoreAndReturn( RCC_REQUEST_OK );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Deinit( LPTIM_PERIPH_1 ) );

    UtLpTim_InitInstance( LPTIM_PERIPH_1,
                          LPTIM_CLK_SRC_LPTIM1_PCLK1,
                          NVIC_PERIPH_IRQ_LPTIM1,
                          LPTIM_MODE_ENCODER,
                          UT_LPTIM_PERIOD_US );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_EncoderConfig( LPTIM_PERIPH_1, &encoderConfig ) );
}

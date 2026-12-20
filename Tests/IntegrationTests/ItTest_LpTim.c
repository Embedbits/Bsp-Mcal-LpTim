/**
 * \author Mr.Nobody
 * \file ItTest_LpTim.c
 * \ingroup LpTim
 * \brief Integration tests of the Low-Power Timer (LPTIM) module on target.
 *
 * LpTim module runs on the MCU together with real RCC and NVIC modules and hardware. Tests
 * verify behavior which cannot be verified by unit tests (emulated registers): the instance
 * actually enables after the RCC reset of the restore (device erratum AB#2436), the auto-reload /
 * compare write confirmations arrive from the real hardware, the achieved period is close to the
 * requested one, the counter runs, the update interrupt calls the callbacks, a stopped instance
 * starts again and the features of the LPTIM variant (older LPTIM of the classic STM32H7 lines,
 * LPTIM of STM32H7R / STM32H7S) are offered or rejected.
 *
 * Used resources:
 * - LPTIM1 (APB1 bus clock PCLK1 kernel clock) - present on every STM32H7 line, no GPIO pin is
 *   needed (no channel output / trigger / external clock pin is configured)
 *
 * \note Waiting is bounded by number of loop iterations (no reference timer), limits are set
 *       with large margin for the default system clock (HSI 64 MHz).
 */

/* ============================= INCLUDES =================================== */
#include "unity.h"                          /* Unity testing framework        */
#include "IntegrationTesting.h"             /* Integration testing on target  */
#include "LpTim_Port.h"                     /* Module under test              */
#include "Stm32.h"                          /* STM32H7RS family macro         */
/* ============================= TYPEDEFS =================================== */

/* ======================= FORWARD DECLARATIONS ============================= */

static lpTim_RequestState_t  ItLpTim_Init_Module      ( lpTim_Period_us_t period );
static void                  ItLpTim_Callback         ( void );
static uint32_t              ItLpTim_Wait_Callbacks   ( uint32_t callbackCnt );
static lpTim_FunctionState_t ItLpTim_Wait_CounterMoves( void );

/* ========================= SYMBOLIC CONSTANTS ============================= */

/** Period used by the tests (us) */
#define IT_LPTIM_PERIOD_US                  ( 1000u )

/** Shorter period used by the period round-trip test (us) */
#define IT_LPTIM_PERIOD_SHORT_US            ( 500u )

/** Acceptable rounding margin of the achieved period (us) */
#define IT_LPTIM_PERIOD_MARGIN_US           ( 50u )

/** Bound of the wait loops (iterations, several 100 ms at 64 MHz) */
#define IT_LPTIM_WAIT_LOOPS                 ( 5000000u )

/** Count of update callbacks awaited in the continuous mode */
#define IT_LPTIM_PERIODIC_CALLBACKS         ( 3u )

/** Repetition value of the repetition test */
#define IT_LPTIM_REPETITION                 ( 2u )

/** PWM duty cycle of the features test (0.1 %) */
#define IT_LPTIM_DUTY_PERMILLE              ( 500u )

/* ========================== LOCAL VARIABLES =============================== */

/** Count of calls of the update callback */
static volatile uint32_t itLpTim_CallbackCnt;

/* ============================= TEST SETUP ================================= */

void setUp( void )
{
    itLpTim_CallbackCnt = 0u;
}


void tearDown( void )
{
    /* Peripheral state is cleared by system reset after the test case */
}

/* ============================== TEST CASES ================================= */

/**
 * \brief Verifies that LpTim_Init() enables LPTIM1 on real hardware after the RCC reset of the restore.
 *
 * \note    Device errata bug AB#2436 (ES0392 2.17.1 "Device may remain stuck in LPTIM interrupt when entering
 *          Stop mode"): the instance is reset by the RCC instead of clearing LPTIM_CR.ENABLE.
 *
 * \par Expected results
 * LpTim_Init() returns LPTIM_REQUEST_OK (the ARR write of the restored instance is confirmed by the hardware) and
 * the instance reports LPTIM_FUNCTION_INACTIVE (configured, not started); LpTim_Deinit() returns LPTIM_REQUEST_OK.
 */
void It_LpTim_Init_PclkSrc_InstanceConfigured( void )
{
    lpTim_FunctionState_t runState = LPTIM_FUNCTION_ACTIVE;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, ItLpTim_Init_Module( IT_LPTIM_PERIOD_US ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_State( LPTIM_PERIPH_1, &runState ) );
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_INACTIVE, runState );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Deinit( LPTIM_PERIPH_1 ) );
}


/**
 * \brief Verifies the counter of a started instance runs and a stopped instance starts again.
 *
 * \note    Device errata bug AB#2436 (ES0392 2.17.1, ES0596 2.12.1 "Device may remain stuck in LPTIM interrupt
 *          when entering Stop mode"): LpTim_Set_Stop() resets the instance by the RCC and writes its configuration
 *          again.
 *
 * \par Expected results
 * After LpTim_Set_Start() the counter moves and the run state is active; after LpTim_Set_Stop() the run state is
 * inactive, the period is unchanged; after a second LpTim_Set_Start() the counter moves again.
 */
void It_LpTim_SetStart_SetStop_RestartCounts( void )
{
    lpTim_FunctionState_t runState   = LPTIM_FUNCTION_INACTIVE;
    lpTim_FunctionState_t moves      = LPTIM_FUNCTION_INACTIVE;
    lpTim_Period_us_t     readPeriod = 0u;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, ItLpTim_Init_Module( IT_LPTIM_PERIOD_US ) );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_State( LPTIM_PERIPH_1, &runState ) );
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_ACTIVE, runState );
    moves = ItLpTim_Wait_CounterMoves();
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_ACTIVE, moves );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Stop( LPTIM_PERIPH_1 ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_State( LPTIM_PERIPH_1, &runState ) );
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_INACTIVE, runState );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_Period( LPTIM_PERIPH_1, &readPeriod ) );
    TEST_ASSERT_UINT32_WITHIN( IT_LPTIM_PERIOD_MARGIN_US, IT_LPTIM_PERIOD_US, readPeriod );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );
    moves = ItLpTim_Wait_CounterMoves();
    TEST_ASSERT_EQUAL( LPTIM_FUNCTION_ACTIVE, moves );
}


/**
 * \brief Verifies the achieved period of LpTim_Set_Period() / LpTim_Get_Period() on real hardware, confirmed by
 *        the real LPTIM_ISR.ARROK flag.
 *
 * \par Expected results
 * LpTim_Set_Period() returns LPTIM_REQUEST_OK (the write is confirmed by the real hardware within the bounded wait)
 * and LpTim_Get_Period() reads back a period close to the requested one.
 */
void It_LpTim_SetPeriod_GetPeriod_RoundTrips( void )
{
    lpTim_Period_us_t readPeriod = 0u;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, ItLpTim_Init_Module( IT_LPTIM_PERIOD_US ) );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Period( LPTIM_PERIPH_1, IT_LPTIM_PERIOD_SHORT_US ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Get_Period( LPTIM_PERIPH_1, &readPeriod ) );
    TEST_ASSERT_UINT32_WITHIN( IT_LPTIM_PERIOD_MARGIN_US, IT_LPTIM_PERIOD_SHORT_US, readPeriod );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Deinit( LPTIM_PERIPH_1 ) );
}


/**
 * \brief Verifies the one-shot timeout calls its callback once from the update interrupt.
 *
 * \par Expected results
 * LpTim_Set_Timeout() returns LPTIM_REQUEST_OK (on the older LPTIM the update interrupt is enabled by the reset and
 * restore of the stopped instance); the callback is called exactly once within the bounded wait and not again
 * afterwards (single counting).
 */
void It_LpTim_SetTimeout_CallbackCalledOnce( void )
{
    uint32_t callbackCnt = 0u;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, ItLpTim_Init_Module( IT_LPTIM_PERIOD_US ) );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Timeout( LPTIM_PERIPH_1, IT_LPTIM_PERIOD_US, ItLpTim_Callback ) );
    callbackCnt = ItLpTim_Wait_Callbacks( 1u );
    TEST_ASSERT_EQUAL_UINT32( 1u, callbackCnt );

    callbackCnt = ItLpTim_Wait_Callbacks( IT_LPTIM_PERIODIC_CALLBACKS );
    TEST_ASSERT_EQUAL_UINT32( 1u, callbackCnt );
}


/**
 * \brief Verifies the update interrupt of the continuous mode calls the callback periodically.
 *
 * \par Expected results
 * With the update event enabled and the callback registered before the start, the callback is called at least
 * three times within the bounded wait; LpTim_Set_Stop() returns LPTIM_REQUEST_OK.
 */
void It_LpTim_UpdateIrq_Continuous_CallsCallbackPeriodically( void )
{
    uint32_t callbackCnt = 0u;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, ItLpTim_Init_Module( IT_LPTIM_PERIOD_US ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK,
                       LpTim_Set_IrqCallback( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE, ItLpTim_Callback ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_IrqActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Start( LPTIM_PERIPH_1, LPTIM_START_CONTINUOUS ) );

    callbackCnt = ItLpTim_Wait_Callbacks( IT_LPTIM_PERIODIC_CALLBACKS );
    TEST_ASSERT_TRUE( IT_LPTIM_PERIODIC_CALLBACKS <= callbackCnt );

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Stop( LPTIM_PERIPH_1 ) );
}


/**
 * \brief Verifies the features of the LPTIM variant on real hardware.
 *
 * \par Expected results
 * STM32H7R / STM32H7S (LPTIM1 with channels): the repetition counter and the channel 2 PWM are accepted (their
 * writes confirmed by the hardware). Older LPTIM of the classic lines: the repetition counter, the channel 2, the
 * input capture and the DMA request are rejected with LPTIM_REQUEST_ERROR, the channel 1 PWM is accepted.
 */
void It_LpTim_Features_MatchVariant( void )
{
    lpTim_ChannelConfig_t channelConfig;

    channelConfig.Mode        = LPTIM_CHANNEL_PWM;
    channelConfig.Polarity    = LPTIM_POLARITY_HIGH;
    channelConfig.InputFilter = LPTIM_FILTER_NONE;

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, ItLpTim_Init_Module( IT_LPTIM_PERIOD_US ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_ChannelConfig( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, &channelConfig ) );

#if defined(STM32H7RS)
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_Repetition( LPTIM_PERIPH_1, IT_LPTIM_REPETITION ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_ChannelConfig( LPTIM_PERIPH_1, LPTIM_CHANNEL_2, &channelConfig ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_DmaRequestActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );
#else
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_Repetition( LPTIM_PERIPH_1, IT_LPTIM_REPETITION ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       LpTim_Set_ChannelConfig( LPTIM_PERIPH_1, LPTIM_CHANNEL_2, &channelConfig ) );
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR, LpTim_Set_DmaRequestActive( LPTIM_PERIPH_1, LPTIM_EVENT_UPDATE ) );

    channelConfig.Mode = LPTIM_CHANNEL_INPUT_CAPTURE;
    TEST_ASSERT_EQUAL( LPTIM_REQUEST_ERROR,
                       LpTim_Set_ChannelConfig( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, &channelConfig ) );
#endif /* STM32H7RS */

    TEST_ASSERT_EQUAL( LPTIM_REQUEST_OK, LpTim_Set_PwmDuty( LPTIM_PERIPH_1, LPTIM_CHANNEL_1, IT_LPTIM_DUTY_PERMILLE ) );
}

/* ========================== LOCAL FUNCTIONS =============================== */

/**
 * \brief Initializes LPTIM1 in the time base mode (APB1 bus clock, given period).
 *
 * \param period [in]: Requested period in us.
 * \return Result of LpTim_Init()
 */
static lpTim_RequestState_t ItLpTim_Init_Module( lpTim_Period_us_t period )
{
    lpTim_Config_t lpTimConfig;

    (void)LpTim_Get_DefaultConfig( &lpTimConfig );
    lpTimConfig.PeriphId = LPTIM_PERIPH_1;
    lpTimConfig.ClkSrc   = LPTIM_CLK_SRC_LPTIM1_PCLK1;
    lpTimConfig.Mode     = LPTIM_MODE_TIMEBASE;
    lpTimConfig.Period   = period;

    return ( LpTim_Init( &lpTimConfig ) );
}


/** Update callback, counts its own calls (interrupt context) */
static void ItLpTim_Callback( void )
{
    itLpTim_CallbackCnt++;
}


/**
 * \brief Waits (bounded) until the update callback was called the given count of times.
 *
 * \param callbackCnt [in]: Awaited count of calls.
 * \return Count of calls at the end of the wait.
 */
static uint32_t ItLpTim_Wait_Callbacks( uint32_t callbackCnt )
{
    uint32_t currentCnt = itLpTim_CallbackCnt;

    for( uint32_t loopIdx = 0u;
         ( IT_LPTIM_WAIT_LOOPS > loopIdx    ) &&
         ( callbackCnt         > currentCnt )    ;
         loopIdx++ )
    {
        currentCnt = itLpTim_CallbackCnt;
    }

    return ( itLpTim_CallbackCnt );
}


/**
 * \brief Waits (bounded) until the counter of LPTIM1 reads another value than at the start of the wait.
 *
 * \return LPTIM_FUNCTION_ACTIVE if the counter moved within the wait.
 */
static lpTim_FunctionState_t ItLpTim_Wait_CounterMoves( void )
{
    lpTim_FunctionState_t moved   = LPTIM_FUNCTION_INACTIVE;
    lpTim_Counter_t       first   = 0u;
    lpTim_Counter_t       current = 0u;

    (void)LpTim_Get_Counter( LPTIM_PERIPH_1, &first );

    for( uint32_t loopIdx = 0u;
         ( IT_LPTIM_WAIT_LOOPS     > loopIdx ) &&
         ( LPTIM_FUNCTION_INACTIVE == moved  )    ;
         loopIdx++ )
    {
        (void)LpTim_Get_Counter( LPTIM_PERIPH_1, &current );

        if( first != current )
        {
            moved = LPTIM_FUNCTION_ACTIVE;
        }
        else
        {
            /* The counter did not move yet */
        }
    }

    return ( moved );
}

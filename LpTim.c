/**
 * \author Mr.Nobody
 * \file LpTim.c
 * \ingroup LpTim
 * \brief LpTim module implementation for STM32H7 and STM32H7R / STM32H7S
 *
 * The data handling modes (POLL / ISR / DMA) share the same configuration
 * structure and callbacks as required by the project convention: an event is
 * polled by calling \ref LpTim_Get_Capture / \ref LpTim_Get_Counter / \ref
 * LpTim_Task without enabling it, interrupt-driven by \ref LpTim_Set_IrqActive
 * (the callback registered by \ref LpTim_Set_IrqCallback is then called from
 * the instance's interrupt) and DMA-driven by \ref LpTim_Set_DmaRequestActive
 * (the Gpdma module's own API configures the channel, source and destination
 * of the transfer). The module does not need a separate source file per mode:
 * unlike a byte stream (Usart, Spi, ...), the LPTIM has no data buffer of its
 * own to poll / push / pull, only events, so the three modes differ only in
 * which register bit is set, which this single file covers.
 *
 * Two LPTIM variants are served:
 * - the older LPTIM of the classic STM32H7 lines (RM0433, RM0399, RM0455,
 *   RM0468): LPTIM_IER and LPTIM_CMP, one output (the channel 1 of the
 *   interface), no capture / compare channels, no repetition counter, no DMA
 *   requests, the encoder mode on LPTIM1 and LPTIM2 only;
 * - the LPTIM of STM32H7R / STM32H7S (RM0477): LPTIM1 .. LPTIM3 as STM32H5
 *   (two channels, input capture, encoder mode, repetition counter, DMA
 *   requests), LPTIM4 / LPTIM5 with the single output of the older type.
 *
 * Register write rules of the reference manuals: LPTIM_CFGR (and LPTIM_IER of
 * the older LPTIM) only with the instance disabled, LPTIM_ARR / the compare
 * registers / LPTIM_RCR / LPTIM_DIER only with the instance enabled and each
 * write confirmed by its ISR flag before the next one. The instance is never
 * disabled by clearing LPTIM_CR.ENABLE (device erratum "Device may remain
 * stuck in LPTIM interrupt when entering Stop mode", AB#2436): the reset of the
 * RCC disables it, the module then writes the configuration again (\ref
 * LpTim_Restore_Config). A change of LPTIM_CFGR / LPTIM_IER / LPTIM_CCMR1 is
 * therefore accepted on a stopped instance only.
 *
 */

/* ============================= INCLUDES =================================== */
#include "LpTim.h"                          /* Module private header          */
#include "Exti_Port.h"                      /* Wake-up line from Stop mode    */
#include "Stm32.h"                          /* Core intrinsics (__DSB)        */
/* ========================== PRIVATE DECLARATIONS =========================== */

static lpTim_RequestState_t  LpTim_CalcPrescaler        ( lpTim_PeriphId_t periphId,
                                                          lpTim_Period_us_t period,
                                                          uint32_t * const prescReg,
                                                          lpTim_Counter_t * const arrValue );
static lpTim_RequestState_t  LpTim_CalcArrFixedPrescaler( lpTim_PeriphId_t periphId,
                                                          lpTim_Period_us_t period,
                                                          lpTim_Counter_t * const arrValue );
static lpTim_Counter_t       LpTim_Calc_SingleOutputCmp ( lpTim_Counter_t arrValue, lpTim_Duty_permille_t duty );
static lpTim_RequestState_t  LpTim_Reg_Set_ArrConfirmed ( lpTim_PeriphId_t periphId, lpTim_Counter_t arrValue );
static lpTim_RequestState_t  LpTim_Reg_Set_CcrConfirmed ( lpTim_PeriphId_t periphId,
                                                          lpTim_ChannelId_t channelId,
                                                          lpTim_Counter_t ccrValue );
#if defined(STM32H7RS)
static lpTim_RequestState_t  LpTim_Reg_Set_RcrConfirmed ( lpTim_PeriphId_t periphId, lpTim_Repetition_t repetition );
static lpTim_RequestState_t  LpTim_Reg_Set_DierConfirmed( lpTim_PeriphId_t periphId, lpTim_RegValue_t dierValue );
static lpTim_RequestState_t  LpTim_Set_ChannelCcmr      ( lpTim_PeriphId_t periphId,
                                                          lpTim_ChannelId_t channelId,
                                                          const lpTim_ChannelConfig_t * const channelConfig );
static uint32_t              LpTim_Event_DmaBit         ( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId );
#endif /* STM32H7RS */
static lpTim_RequestState_t  LpTim_Set_SingleOutput     ( lpTim_PeriphId_t periphId,
                                                          lpTim_ChannelId_t channelId,
                                                          const lpTim_ChannelConfig_t * const channelConfig );
static lpTim_RequestState_t  LpTim_Write_Dier           ( lpTim_PeriphId_t periphId, lpTim_RegValue_t dierValue );
static lpTim_RequestState_t  LpTim_Restore_Config       ( lpTim_PeriphId_t periphId );
static void                  LpTim_Release              ( lpTim_PeriphId_t periphId );
static lpTim_FunctionState_t LpTim_Event_IsAvailable    ( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId );
static uint32_t              LpTim_Event_DierBit        ( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId );
static uint32_t              LpTim_Event_IsrBit         ( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId );
static void                  LpTim_Isr_Common           ( lpTim_PeriphId_t periphId );

#if defined(LPTIM1)
static void LpTim_Isr_Lptim1( void );
#endif
#if defined(LPTIM2)
static void LpTim_Isr_Lptim2( void );
#endif
#if defined(LPTIM3)
static void LpTim_Isr_Lptim3( void );
#endif
#if defined(LPTIM4)
static void LpTim_Isr_Lptim4( void );
#endif
#if defined(LPTIM5)
static void LpTim_Isr_Lptim5( void );
#endif

/* ========================== SYMBOLIC CONSTANTS ============================ */

/** \brief Module version */
#define LPTIM_MODULE_VERSION_MAJOR     ( 1u )
#define LPTIM_MODULE_VERSION_MINOR     ( 0u )
#define LPTIM_MODULE_VERSION_PATCH     ( 0u )

/** \brief Count of selectable prescaler steps (CFGR.PRESC = 0 .. 7, divider 1 .. 128) */
#define LPTIM_PRESCALER_STEP_CNT       ( 8u )

/** \brief Largest value the 16-bit counter / auto-reload register can hold */
#define LPTIM_COUNTER_MAX              ( 0xFFFFu )

/** \brief Mask selecting every bit of a 32-bit register (unrestricted read) */
#define LPTIM_REG_MASK_ALL             ( 0xFFFFFFFFu )

/** \brief Register value without any bit set (reset value of the restored registers) */
#define LPTIM_REG_CLEAR                ( 0u )

/** \brief Interrupt / DMA request bit of an event the instance does not have */
#define LPTIM_EVENT_NO_BIT             ( 0u )

/** \brief Field value of LPTIM_CCMR1.CCxSEL for the input capture and of CCxP for the low polarity */
#define LPTIM_CCMR1_FIELD_SET          ( 1u )

/**
 * \brief Smallest count of active (and of inactive) counter steps of the single output PWM: LPTIM_CMP
 *        must be smaller than LPTIM_ARR and the output is delayed by one kernel clock (no 0 % / 100 %)
 */
#define LPTIM_SINGLE_OUTPUT_MIN_STEPS  ( 1u )

/** \brief Write confirmation flag of LPTIM_CCR1 (LPTIM_CMP of the older LPTIM) */
#if defined(STM32H7RS)
#define LPTIM_ISR_CCR1_OK              ( LPTIM_ISR_CMP1OK )
#else
#define LPTIM_ISR_CCR1_OK              ( LPTIM_ISR_CMPOK )
#endif /* STM32H7RS */

/* =============================== MACROS =================================== */

/* ========================== EXPORTED VARIABLES ============================ */

/* =========================== LOCAL VARIABLES =============================== */

/** \brief Run-time state of every available LPTIM instance, indexed by lpTim_PeriphId_t */
static lpTim_State_t lpTim_State[ LPTIM_PERIPH_CNT ];

/** \brief Register values of an instance after the reset of the RCC */
static const lpTim_RegImage_t lpTim_ResetImage = { 0u };

/** \brief Configuration of the direct EXTI wake-up line of an instance */
static const exti_LineConfig_t lpTim_WakeupLineConfig =
{
    .LineMode    = EXTI_LINE_MODE_INTERRUPT, /**< Wakes the core with the interrupt of the instance */
    .TriggerEdge = EXTI_TRIGGER_EDGE_NONE    /**< Direct line, no edge                              */
};

/** \brief Rcc identification, instance and Stop mode capability of every lpTim_ClkSource_t item (same order, guards) */
static const lpTim_ClkSrcInfo_t lpTim_ClkSrcInfo[ LPTIM_CLK_SRC_CNT ] =
{
#if defined(LPTIM1)
    { RCC_PERIPH_LPTIM1_PCLK1, LPTIM_PERIPH_1, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM1_PCLK1 */
    { RCC_PERIPH_LPTIM1_PLL2P, LPTIM_PERIPH_1, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM1_PLL2P */
    { RCC_PERIPH_LPTIM1_PLL3R, LPTIM_PERIPH_1, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM1_PLL3R */
    { RCC_PERIPH_LPTIM1_LSE  , LPTIM_PERIPH_1, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM1_LSE   */
    { RCC_PERIPH_LPTIM1_LSI  , LPTIM_PERIPH_1, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM1_LSI   */
    { RCC_PERIPH_LPTIM1_LPCLK, LPTIM_PERIPH_1, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM1_LPCLK */
#endif
#if defined(LPTIM2)
    { RCC_PERIPH_LPTIM2_PCLK4, LPTIM_PERIPH_2, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM2_PCLK4 */
    { RCC_PERIPH_LPTIM2_PLL2P, LPTIM_PERIPH_2, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM2_PLL2P */
    { RCC_PERIPH_LPTIM2_PLL3R, LPTIM_PERIPH_2, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM2_PLL3R */
    { RCC_PERIPH_LPTIM2_LSE  , LPTIM_PERIPH_2, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM2_LSE   */
    { RCC_PERIPH_LPTIM2_LSI  , LPTIM_PERIPH_2, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM2_LSI   */
    { RCC_PERIPH_LPTIM2_LPCLK, LPTIM_PERIPH_2, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM2_LPCLK */
#endif
#if defined(LPTIM3)
    { RCC_PERIPH_LPTIM3_PCLK4, LPTIM_PERIPH_3, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM3_PCLK4 */
    { RCC_PERIPH_LPTIM3_PLL2P, LPTIM_PERIPH_3, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM3_PLL2P */
    { RCC_PERIPH_LPTIM3_PLL3R, LPTIM_PERIPH_3, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM3_PLL3R */
    { RCC_PERIPH_LPTIM3_LSE  , LPTIM_PERIPH_3, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM3_LSE   */
    { RCC_PERIPH_LPTIM3_LSI  , LPTIM_PERIPH_3, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM3_LSI   */
    { RCC_PERIPH_LPTIM3_LPCLK, LPTIM_PERIPH_3, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM3_LPCLK */
#endif
#if defined(LPTIM4)
    { RCC_PERIPH_LPTIM4_PCLK4, LPTIM_PERIPH_4, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM4_PCLK4 */
    { RCC_PERIPH_LPTIM4_PLL2P, LPTIM_PERIPH_4, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM4_PLL2P */
    { RCC_PERIPH_LPTIM4_PLL3R, LPTIM_PERIPH_4, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM4_PLL3R */
    { RCC_PERIPH_LPTIM4_LSE  , LPTIM_PERIPH_4, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM4_LSE   */
    { RCC_PERIPH_LPTIM4_LSI  , LPTIM_PERIPH_4, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM4_LSI   */
    { RCC_PERIPH_LPTIM4_LPCLK, LPTIM_PERIPH_4, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM4_LPCLK */
#endif
#if defined(LPTIM5)
    { RCC_PERIPH_LPTIM5_PCLK4, LPTIM_PERIPH_5, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM5_PCLK4 */
    { RCC_PERIPH_LPTIM5_PLL2P, LPTIM_PERIPH_5, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM5_PLL2P */
    { RCC_PERIPH_LPTIM5_PLL3R, LPTIM_PERIPH_5, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM_CLK_SRC_LPTIM5_PLL3R */
    { RCC_PERIPH_LPTIM5_LSE  , LPTIM_PERIPH_5, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM5_LSE   */
    { RCC_PERIPH_LPTIM5_LSI  , LPTIM_PERIPH_5, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM5_LSI   */
    { RCC_PERIPH_LPTIM5_LPCLK, LPTIM_PERIPH_5, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM_CLK_SRC_LPTIM5_LPCLK */
#endif
};

_Static_assert( ( sizeof( lpTim_ClkSrcInfo ) / sizeof( lpTim_ClkSrcInfo_t ) ) == LPTIM_CLK_SRC_CNT,
                 "LpTim: lpTim_ClkSrcInfo has incorrect size." );


/**
 * \brief Features of every available LPTIM instance, indexed by lpTim_PeriphId_t (RM0433 Table 355,
 *        RM0399, RM0455 Table 337, RM0468 Table 370, RM0477 Table 478)
 */
static const lpTim_Features_t lpTim_Features[ LPTIM_PERIPH_CNT ] =
{
#if defined(STM32H7RS)
    { LPTIM_FUNCTION_ACTIVE  , LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM1: two channels, encoder mode */
    { LPTIM_FUNCTION_ACTIVE  , LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM2: two channels, encoder mode */
    { LPTIM_FUNCTION_ACTIVE  , LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM3: two channels, encoder mode */
    { LPTIM_FUNCTION_INACTIVE, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM4: single output              */
    { LPTIM_FUNCTION_INACTIVE, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM5: single output              */
#else
#if defined(LPTIM1)
    { LPTIM_FUNCTION_INACTIVE, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM1: single output, encoder mode */
#endif
#if defined(LPTIM2)
    { LPTIM_FUNCTION_INACTIVE, LPTIM_FUNCTION_ACTIVE   }, /**< LPTIM2: single output, encoder mode */
#endif
#if defined(LPTIM3)
    { LPTIM_FUNCTION_INACTIVE, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM3: single output               */
#endif
#if defined(LPTIM4)
    { LPTIM_FUNCTION_INACTIVE, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM4: single output               */
#endif
#if defined(LPTIM5)
    { LPTIM_FUNCTION_INACTIVE, LPTIM_FUNCTION_INACTIVE }, /**< LPTIM5: single output               */
#endif
#endif /* STM32H7RS */
};

_Static_assert( ( sizeof( lpTim_Features ) / sizeof( lpTim_Features_t ) ) == LPTIM_PERIPH_CNT,
                 "LpTim: lpTim_Features has incorrect size." );


/** \brief NVIC interrupt identification matching every lpTim_PeriphId_t item, same order and guards */
static const nvic_PeriphIrqList_t lpTim_PeriphIrq[ LPTIM_PERIPH_CNT ] =
{
#if defined(LPTIM1)
    NVIC_PERIPH_IRQ_LPTIM1, /**< LPTIM_PERIPH_1 interrupt */
#endif
#if defined(LPTIM2)
    NVIC_PERIPH_IRQ_LPTIM2, /**< LPTIM_PERIPH_2 interrupt */
#endif
#if defined(LPTIM3)
    NVIC_PERIPH_IRQ_LPTIM3, /**< LPTIM_PERIPH_3 interrupt */
#endif
#if defined(LPTIM4)
    NVIC_PERIPH_IRQ_LPTIM4, /**< LPTIM_PERIPH_4 interrupt */
#endif
#if defined(LPTIM5)
    NVIC_PERIPH_IRQ_LPTIM5, /**< LPTIM_PERIPH_5 interrupt */
#endif
};

_Static_assert( ( sizeof( lpTim_PeriphIrq ) / sizeof( nvic_PeriphIrqList_t ) ) == LPTIM_PERIPH_CNT,
                 "LpTim: lpTim_PeriphIrq has incorrect size." );


/** \brief Direct EXTI wake-up line matching every lpTim_PeriphId_t item, same order and guards */
static const exti_LineId_t lpTim_WakeupLine[ LPTIM_PERIPH_CNT ] =
{
#if defined(LPTIM1)
    EXTI_LINE_LPTIM1, /**< LPTIM_PERIPH_1 wake-up line */
#endif
#if defined(LPTIM2)
    EXTI_LINE_LPTIM2, /**< LPTIM_PERIPH_2 wake-up line */
#endif
#if defined(LPTIM3)
    EXTI_LINE_LPTIM3, /**< LPTIM_PERIPH_3 wake-up line */
#endif
#if defined(LPTIM4)
    EXTI_LINE_LPTIM4, /**< LPTIM_PERIPH_4 wake-up line */
#endif
#if defined(LPTIM5)
    EXTI_LINE_LPTIM5, /**< LPTIM_PERIPH_5 wake-up line */
#endif
};

_Static_assert( ( sizeof( lpTim_WakeupLine ) / sizeof( exti_LineId_t ) ) == LPTIM_PERIPH_CNT,
                 "LpTim: lpTim_WakeupLine has incorrect size." );


/** \brief Interrupt handler of every available LPTIM instance, indexed by lpTim_PeriphId_t */
static const nvic_IsrCallback_t lpTim_IsrHandler[ LPTIM_PERIPH_CNT ] =
{
#if defined(LPTIM1)
    LpTim_Isr_Lptim1, /**< LPTIM_PERIPH_1 interrupt handler */
#endif
#if defined(LPTIM2)
    LpTim_Isr_Lptim2, /**< LPTIM_PERIPH_2 interrupt handler */
#endif
#if defined(LPTIM3)
    LpTim_Isr_Lptim3, /**< LPTIM_PERIPH_3 interrupt handler */
#endif
#if defined(LPTIM4)
    LpTim_Isr_Lptim4, /**< LPTIM_PERIPH_4 interrupt handler */
#endif
#if defined(LPTIM5)
    LpTim_Isr_Lptim5, /**< LPTIM_PERIPH_5 interrupt handler */
#endif
};

_Static_assert( ( sizeof( lpTim_IsrHandler ) / sizeof( nvic_IsrCallback_t ) ) == LPTIM_PERIPH_CNT,
                 "LpTim: lpTim_IsrHandler has incorrect size." );

/* ========================== PRIVATE FUNCTIONS ============================== */

/**
 * \brief Computes the smallest prescaler and the resulting ARR value for a requested period
 *
 * \param periphId  [in]  : Instance (its cached kernel clock frequency is used).
 * \param period    [in]  : Requested period in us.
 * \param prescReg  [out] : CFGR.PRESC field value (0 .. 7) achieving the smallest resolution step.
 * \param arrValue  [out] : Auto-reload value (ARR = ticks - 1) at the chosen prescaler.
 *
 * \return LPTIM_REQUEST_OK if a prescaler/ARR pair was found, LPTIM_REQUEST_ERROR if the
 *         requested period does not fit in the 16-bit counter at any prescaler.
 */
static lpTim_RequestState_t LpTim_CalcPrescaler( lpTim_PeriphId_t periphId,
                                                 lpTim_Period_us_t period,
                                                 uint32_t * const prescReg,
                                                 lpTim_Counter_t * const arrValue )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    uint64_t             ticks    = 0u;
    uint32_t             presc    = 0u;
    uint8_t              found    = 0u;

    for( presc = 0u;
         ( LPTIM_PRESCALER_STEP_CNT > presc ) &&
         ( 0u                       == found )    ;
         presc++ )
    {
        ticks = ( (uint64_t)period * lpTim_State[periphId].ClkFreqHz ) /
                ( (uint64_t)LPTIM_US_PER_SECOND * ( (uint64_t)1u << presc ) );

        if( ( LPTIM_COUNTER_MAX >= ticks ) &&
            ( 0u                <  ticks )    )
        {
            found = 1u;
        }
        else
        {
            /* This prescaler does not fit, the next (coarser) one is tried */
        }
    }

    if( 0u != found )
    {
        *prescReg = ( presc - 1u );
        *arrValue = (lpTim_Counter_t)( ticks - 1u );
        retState  = LPTIM_REQUEST_OK;
    }
    else
    {
        *prescReg = 0u;
        *arrValue = 0u;
        retState  = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Computes the ARR value of a requested period at the prescaler the instance already runs with
 *
 * The prescaler (CFGR.PRESC) is fixed by \ref LpTim_Init, so the auto-reload value has to be
 * computed for that prescaler, not for the smallest one that would fit the new period.
 *
 * \param periphId [in]  : Instance (its cached kernel clock frequency and CFGR.PRESC are used).
 * \param period   [in]  : Requested period in us.
 * \param arrValue [out] : Auto-reload value (ARR = ticks - 1) at the current prescaler.
 *
 * \return LPTIM_REQUEST_OK if the period fits the 16-bit counter, LPTIM_REQUEST_ERROR otherwise
 *         (too short for one tick or too long for the counter).
 */
static lpTim_RequestState_t LpTim_CalcArrFixedPrescaler( lpTim_PeriphId_t periphId,
                                                         lpTim_Period_us_t period,
                                                         lpTim_Counter_t * const arrValue )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    uint32_t             prescReg = 0u;
    uint64_t             ticks    = 0u;

    prescReg = LpTim_Get_RegVal( periphId, LPTIM_REG_CFGR, LPTIM_CFGR_PRESC ) >> LPTIM_CFGR_PRESC_Pos;

    ticks = ( (uint64_t)period * lpTim_State[periphId].ClkFreqHz ) /
            ( (uint64_t)LPTIM_US_PER_SECOND * ( (uint64_t)1u << prescReg ) );

    if( ( LPTIM_COUNTER_MAX >= ticks ) &&
        ( 0u                <  ticks )    )
    {
        *arrValue = (lpTim_Counter_t)( ticks - 1u );
        retState  = LPTIM_REQUEST_OK;
    }
    else
    {
        *arrValue = 0u;
        retState  = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Computes LPTIM_CMP of the single output for a PWM duty cycle
 *
 * The single output (older LPTIM, LPTIM4 / LPTIM5 of STM32H7R / STM32H7S) is set while LPTIM_CNT
 * exceeds LPTIM_CMP and reset at the auto-reload match (RM0433 43.4.10, RM0477 46.4.10; WAVPOL = 1
 * inverts it for the low polarity): the active part of the period is ARR - CMP counter steps of
 * ARR + 1. LPTIM_CMP must be smaller than LPTIM_ARR and the output is delayed by one kernel clock
 * (device erratum "LPTIM events and PWM output are delayed by one kernel clock cycle", AB#2436: no
 * 0 % / 100 % PWM), so the active part is limited to 1 .. ARR counter steps.
 *
 * \param arrValue [in] : Auto-reload value of the instance.
 * \param duty     [in] : Requested duty cycle in 0.1 % (0 .. 1000).
 *
 * \return LPTIM_CMP value.
 */
static lpTim_Counter_t LpTim_Calc_SingleOutputCmp( lpTim_Counter_t arrValue, lpTim_Duty_permille_t duty )
{
    uint32_t activeSteps = (uint32_t)( ( (uint64_t)duty * ( (uint64_t)arrValue + 1u ) ) / LPTIM_DUTY_PERMILLE_MAX );

    if( LPTIM_SINGLE_OUTPUT_MIN_STEPS > activeSteps )
    {
        activeSteps = LPTIM_SINGLE_OUTPUT_MIN_STEPS;
    }
    else
    {
        /* At least one active counter step */
    }

    if( (uint32_t)arrValue < activeSteps )
    {
        activeSteps = (uint32_t)arrValue;
    }
    else
    {
        /* At least one inactive counter step */
    }

    return ( (lpTim_Counter_t)( (uint32_t)arrValue - activeSteps ) );
}


/**
 * \brief Writes the ARR register and waits for the hardware confirmation of the write
 *
 * \param periphId [in] : Instance to configure (enabled).
 * \param arrValue [in] : Requested auto-reload value, kept in the register image once confirmed.
 *
 * \return LPTIM_REQUEST_OK once the write is confirmed, LPTIM_REQUEST_ERROR on timeout.
 */
static lpTim_RequestState_t LpTim_Reg_Set_ArrConfirmed( lpTim_PeriphId_t periphId, lpTim_Counter_t arrValue )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    LpTim_Set_RegVal( periphId, LPTIM_REG_ARR, LPTIM_COUNTER_MAX, (uint32_t)arrValue );
    retState = LpTim_Reg_Wait_RegBitSet( periphId, LPTIM_REG_ISR, LPTIM_ISR_ARROK );
    LpTim_Set_RegBit( periphId, LPTIM_REG_ICR, LPTIM_ISR_ARROK );

    if( LPTIM_REQUEST_OK == retState )
    {
        lpTim_State[periphId].RegImage.Arr = arrValue;
    }
    else
    {
        /* The write was not confirmed, the image keeps the previous value */
    }

    return ( retState );
}


/**
 * \brief Writes a compare register and waits for the hardware confirmation of the write
 *
 * \param periphId  [in] : Instance to configure (enabled).
 * \param channelId [in] : Channel whose compare register is written (LPTIM_CCR1 / LPTIM_CMP for the
 *                         channel 1, LPTIM_CCR2 for the channel 2 of STM32H7R / STM32H7S).
 * \param ccrValue  [in] : Requested compare value, kept in the register image once confirmed.
 *
 * \return LPTIM_REQUEST_OK once the write is confirmed, LPTIM_REQUEST_ERROR on timeout
 *         or for an invalid channel.
 */
static lpTim_RequestState_t LpTim_Reg_Set_CcrConfirmed( lpTim_PeriphId_t periphId,
                                                        lpTim_ChannelId_t channelId,
                                                        lpTim_Counter_t ccrValue )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    lpTim_RegId_t        ccrReg   = LPTIM_REG_CNT;
    uint32_t             okFlag   = 0u;

    if( LPTIM_CHANNEL_1 == channelId )
    {
        ccrReg = LPTIM_REG_CCR1;
        okFlag = LPTIM_ISR_CCR1_OK;
    }
#if defined(STM32H7RS)
    else if( LPTIM_CHANNEL_2 == channelId )
    {
        ccrReg = LPTIM_REG_CCR2;
        okFlag = LPTIM_ISR_CMP2OK;
    }
#endif /* STM32H7RS */
    else
    {
        /* Invalid channel (or the channel 2 of the older LPTIM), nothing is written */
    }

    if( LPTIM_REG_CNT != ccrReg )
    {
        LpTim_Set_RegVal( periphId, ccrReg, LPTIM_COUNTER_MAX, (uint32_t)ccrValue );
        retState = LpTim_Reg_Wait_RegBitSet( periphId, LPTIM_REG_ISR, okFlag );
        LpTim_Set_RegBit( periphId, LPTIM_REG_ICR, okFlag );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    if( ( LPTIM_REQUEST_OK == retState  ) &&
        ( LPTIM_CHANNEL_1  == channelId )    )
    {
        lpTim_State[periphId].RegImage.Ccr1 = ccrValue;
    }
#if defined(STM32H7RS)
    else if( LPTIM_REQUEST_OK == retState )
    {
        lpTim_State[periphId].RegImage.Ccr2 = ccrValue;
    }
#endif /* STM32H7RS */
    else
    {
        /* The write was not confirmed, the image keeps the previous value */
    }

    return ( retState );
}


#if defined(STM32H7RS)
/**
 * \brief Writes the repetition register and waits for the hardware confirmation of the write
 *
 * \param periphId   [in] : Instance to configure (enabled).
 * \param repetition [in] : Requested repetition value, kept in the register image once confirmed.
 *
 * \return LPTIM_REQUEST_OK once the write is confirmed, LPTIM_REQUEST_ERROR on timeout.
 */
static lpTim_RequestState_t LpTim_Reg_Set_RcrConfirmed( lpTim_PeriphId_t periphId, lpTim_Repetition_t repetition )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    LpTim_Set_RegVal( periphId, LPTIM_REG_RCR, LPTIM_RCR_REP, (uint32_t)repetition );
    retState = LpTim_Reg_Wait_RegBitSet( periphId, LPTIM_REG_ISR, LPTIM_ISR_REPOK );
    LpTim_Set_RegBit( periphId, LPTIM_REG_ICR, LPTIM_ISR_REPOK );

    if( LPTIM_REQUEST_OK == retState )
    {
        lpTim_State[periphId].RegImage.Rcr = repetition;
    }
    else
    {
        /* The write was not confirmed, the image keeps the previous value */
    }

    return ( retState );
}


/**
 * \brief Writes the interrupt / DMA request enable register and waits for the confirmation of the write
 *
 * \note Device erratum "Interrupt status flag is cleared by hardware upon writing its corresponding bit
 *       in LPTIM_DIER register" (ES0596 2.12.3, AB#2436): a pending flag of a bit that changes is lost.
 *
 * \param periphId  [in] : Instance to configure (enabled).
 * \param dierValue [in] : Requested register value, kept in the register image once confirmed.
 *
 * \return LPTIM_REQUEST_OK once the write is confirmed, LPTIM_REQUEST_ERROR on timeout.
 */
static lpTim_RequestState_t LpTim_Reg_Set_DierConfirmed( lpTim_PeriphId_t periphId, lpTim_RegValue_t dierValue )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    LpTim_Set_RegVal( periphId, LPTIM_REG_DIER, LPTIM_REG_MASK_ALL, dierValue );
    retState = LpTim_Reg_Wait_RegBitSet( periphId, LPTIM_REG_ISR, LPTIM_ISR_DIEROK );
    LpTim_Set_RegBit( periphId, LPTIM_REG_ICR, LPTIM_ISR_DIEROK );

    if( LPTIM_REQUEST_OK == retState )
    {
        lpTim_State[periphId].RegImage.Dier = dierValue;
    }
    else
    {
        /* The write was not confirmed, the image keeps the previous value */
    }

    return ( retState );
}


/**
 * \brief Configures a capture/compare channel (instances with channels) in LPTIM_CCMR1
 *
 * The CCxSEL, ICxF and CCxP fields must be modified only with the channel disabled and a second
 * write of LPTIM_CCMR1 needs a delay of PRESC x 3 kernel clocks (RM0477 46.7.17): the new value is
 * kept in the register image and written once by the restore of the instance.
 *
 * \param periphId      [in] : Instance of the channel (stopped).
 * \param channelId     [in] : Channel to configure.
 * \param channelConfig [in] : Configuration of the channel.
 *
 * \return Result of the restore of the instance.
 */
static lpTim_RequestState_t LpTim_Set_ChannelCcmr( lpTim_PeriphId_t periphId,
                                                   lpTim_ChannelId_t channelId,
                                                   const lpTim_ChannelConfig_t * const channelConfig )
{
    lpTim_RegValue_t selField  = 0u;
    lpTim_RegValue_t polField  = 0u;
    lpTim_RegValue_t filtField = (lpTim_RegValue_t)channelConfig->InputFilter;
    lpTim_RegValue_t ccmrMask  = 0u;
    lpTim_RegValue_t ccmrValue = 0u;

    if( LPTIM_CHANNEL_INPUT_CAPTURE == channelConfig->Mode )
    {
        selField = LPTIM_CCMR1_FIELD_SET;
    }
    else
    {
        /* Output (PWM / output compare), CCxSEL stays 0 */
    }

    if( LPTIM_POLARITY_LOW == channelConfig->Polarity )
    {
        polField = LPTIM_CCMR1_FIELD_SET;
    }
    else
    {
        /* Active high output / rising edge, CCxP stays 0 */
    }

    if( LPTIM_CHANNEL_1 == channelId )
    {
        ccmrMask  = ( LPTIM_CCMR1_CC1SEL | LPTIM_CCMR1_CC1P | LPTIM_CCMR1_IC1F | LPTIM_CCMR1_CC1E );
        ccmrValue = ( ( selField  << LPTIM_CCMR1_CC1SEL_Pos ) |
                      ( polField  << LPTIM_CCMR1_CC1P_Pos   ) |
                      ( filtField << LPTIM_CCMR1_IC1F_Pos   ) |
                      LPTIM_CCMR1_CC1E                          );
    }
    else
    {
        ccmrMask  = ( LPTIM_CCMR1_CC2SEL | LPTIM_CCMR1_CC2P | LPTIM_CCMR1_IC2F | LPTIM_CCMR1_CC2E );
        ccmrValue = ( ( selField  << LPTIM_CCMR1_CC2SEL_Pos ) |
                      ( polField  << LPTIM_CCMR1_CC2P_Pos   ) |
                      ( filtField << LPTIM_CCMR1_IC2F_Pos   ) |
                      LPTIM_CCMR1_CC2E                          );
    }

    lpTim_State[periphId].RegImage.Ccmr1 = ( lpTim_State[periphId].RegImage.Ccmr1 & ~ccmrMask ) |
                                           ( ccmrValue & ccmrMask );

    return ( LpTim_Restore_Config( periphId ) );
}


/**
 * \brief DIER DMA-request bit mask of an event, LPTIM_EVENT_NO_BIT for an event without a DMA request
 *        (and for every event of an instance without channels)
 */
static uint32_t LpTim_Event_DmaBit( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId )
{
    uint32_t                    retValue = LPTIM_EVENT_NO_BIT;
    const lpTim_FunctionState_t channels = lpTim_Features[periphId].Channels;

    if( LPTIM_FUNCTION_ACTIVE != channels )
    {
        /* No DMA request on an instance without channels (LPTIM4 / LPTIM5) */
        retValue = LPTIM_EVENT_NO_BIT;
    }
    else if( LPTIM_EVENT_UPDATE == eventId )
    {
        retValue = LPTIM_DIER_UEDE;
    }
    else if( LPTIM_EVENT_CAPTURE_1 == eventId )
    {
        retValue = LPTIM_DIER_CC1DE;
    }
    else if( LPTIM_EVENT_CAPTURE_2 == eventId )
    {
        retValue = LPTIM_DIER_CC2DE;
    }
    else
    {
        /* The event has no DMA request */
        retValue = LPTIM_EVENT_NO_BIT;
    }

    return ( retValue );
}
#endif /* STM32H7RS */


/**
 * \brief Configures the single output (older LPTIM, LPTIM4 / LPTIM5 of STM32H7R / STM32H7S) as the channel 1
 *
 * The polarity is LPTIM_CFGR.WAVPOL (the PWM waveform, WAVE = 0): the new value is kept in the
 * register image and written by the restore of the instance (LPTIM_CFGR only with the instance
 * disabled).
 *
 * \param periphId      [in] : Instance of the output (stopped).
 * \param channelId     [in] : LPTIM_CHANNEL_1 (the only channel of the single output).
 * \param channelConfig [in] : PWM or output compare configuration (no input capture).
 *
 * \return Result of the restore of the instance, LPTIM_REQUEST_ERROR for the channel 2 or the input
 *         capture.
 */
static lpTim_RequestState_t LpTim_Set_SingleOutput( lpTim_PeriphId_t periphId,
                                                    lpTim_ChannelId_t channelId,
                                                    const lpTim_ChannelConfig_t * const channelConfig )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( ( LPTIM_CHANNEL_1             == channelId           ) &&
        ( LPTIM_CHANNEL_INPUT_CAPTURE != channelConfig->Mode )    )
    {
        if( LPTIM_POLARITY_LOW == channelConfig->Polarity )
        {
            lpTim_State[periphId].RegImage.Cfgr |= LPTIM_CFGR_WAVPOL;
        }
        else
        {
            lpTim_State[periphId].RegImage.Cfgr &= ~LPTIM_CFGR_WAVPOL;
        }

        retState = LpTim_Restore_Config( periphId );
    }
    else
    {
        /* The single output has neither a channel 2 nor an input capture */
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Writes the interrupt (and DMA request) enable register of an instance
 *
 * STM32H7R / STM32H7S: LPTIM_DIER is written with its write confirmation (instance enabled).
 * Older LPTIM: LPTIM_IER can be written only with the instance disabled (RM0433 43.7.3), the new
 * value is kept in the register image and written by the restore of the instance, so a running
 * instance is rejected.
 *
 * \param periphId  [in] : Instance to configure.
 * \param dierValue [in] : Requested register value.
 *
 * \return LPTIM_REQUEST_OK once the value is written and confirmed, otherwise LPTIM_REQUEST_ERROR.
 */
static lpTim_RequestState_t LpTim_Write_Dier( lpTim_PeriphId_t periphId, lpTim_RegValue_t dierValue )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

#if defined(STM32H7RS)
    retState = LpTim_Reg_Set_DierConfirmed( periphId, dierValue );
#else
    if( LPTIM_FUNCTION_ACTIVE != lpTim_State[periphId].Running )
    {
        lpTim_State[periphId].RegImage.Dier = dierValue;
        retState                            = LpTim_Restore_Config( periphId );
    }
    else
    {
        /* LPTIM_IER of the older LPTIM cannot be changed on a running instance */
        retState = LPTIM_REQUEST_ERROR;
    }
#endif /* STM32H7RS */

    return ( retState );
}


/**
 * \brief Resets the instance by the RCC and writes its configuration again
 *
 * Device erratum "Device may remain stuck in LPTIM interrupt when entering Stop mode" (ES0392 2.17.1,
 * ES0445 2.17.1, ES0478 2.12.1, ES0491 2.15.1, ES0596 2.12.1, AB#2436): an instance is never disabled
 * by clearing LPTIM_CR.ENABLE, the reset of the RCC disables it and clears every register. LPTIM_CFGR
 * (with LPTIM_IER of the older LPTIM and LPTIM_CCMR1) is written with the instance disabled, then the
 * instance is enabled and LPTIM_ARR, the compare registers, LPTIM_RCR and LPTIM_DIER are written with
 * their write confirmation (a register at its reset value is not written). The instance is left
 * enabled and stopped: the counter starts from 0 at the next \ref LpTim_Set_Start.
 *
 * \param periphId [in] : Instance to restore (its clock source and register image are used).
 *
 * \return LPTIM_REQUEST_OK once every write is confirmed, otherwise LPTIM_REQUEST_ERROR.
 */
static lpTim_RequestState_t LpTim_Restore_Config( lpTim_PeriphId_t periphId )
{
    lpTim_RequestState_t   retState = LPTIM_REQUEST_ERROR;
    const lpTim_RegImage_t regImage = lpTim_State[periphId].RegImage;
    const rcc_PeriphId_t   rccId    = lpTim_ClkSrcInfo[ lpTim_State[periphId].ClkSrc ].RccId;
    rcc_RequestState_t     rccState = Rcc_Set_ResetActive( rccId );

    if( RCC_REQUEST_OK == rccState )
    {
        rccState = Rcc_Set_ResetInactive( rccId );
    }
    else
    {
        /* The reset of the instance was not taken */
    }

    if( RCC_REQUEST_OK == rccState )
    {
        LpTim_Set_RegVal( periphId, LPTIM_REG_CFGR, LPTIM_REG_MASK_ALL, regImage.Cfgr );
#if defined(STM32H7RS)
        if( LPTIM_FUNCTION_ACTIVE == lpTim_Features[periphId].Channels )
        {
            LpTim_Set_RegVal( periphId, LPTIM_REG_CCMR1, LPTIM_REG_MASK_ALL, regImage.Ccmr1 );
        }
        else
        {
            /* No capture/compare channel, LPTIM_CCMR1 is reserved */
        }
#else
        LpTim_Set_RegVal( periphId, LPTIM_REG_DIER, LPTIM_REG_MASK_ALL, regImage.Dier );
#endif /* STM32H7RS */
        LpTim_Set_RegBit( periphId, LPTIM_REG_CR, LPTIM_CR_ENABLE );
        retState = LpTim_Reg_Set_ArrConfirmed( periphId, regImage.Arr );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    if( ( LPTIM_REQUEST_OK == retState      ) &&
        ( LPTIM_REG_CLEAR  != regImage.Ccr1 )    )
    {
        retState = LpTim_Reg_Set_CcrConfirmed( periphId, LPTIM_CHANNEL_1, regImage.Ccr1 );
    }
    else
    {
        /* A previous step failed or LPTIM_CCR1 keeps its reset value */
    }

#if defined(STM32H7RS)
    if( ( LPTIM_REQUEST_OK == retState      ) &&
        ( LPTIM_REG_CLEAR  != regImage.Ccr2 )    )
    {
        retState = LpTim_Reg_Set_CcrConfirmed( periphId, LPTIM_CHANNEL_2, regImage.Ccr2 );
    }
    else
    {
        /* A previous step failed or LPTIM_CCR2 keeps its reset value */
    }

    if( ( LPTIM_REQUEST_OK == retState     ) &&
        ( LPTIM_REG_CLEAR  != regImage.Rcr )    )
    {
        retState = LpTim_Reg_Set_RcrConfirmed( periphId, regImage.Rcr );
    }
    else
    {
        /* A previous step failed or LPTIM_RCR keeps its reset value */
    }

    if( ( LPTIM_REQUEST_OK == retState      ) &&
        ( LPTIM_REG_CLEAR  != regImage.Dier )    )
    {
        retState = LpTim_Reg_Set_DierConfirmed( periphId, regImage.Dier );
    }
    else
    {
        /* A previous step failed or LPTIM_DIER keeps its reset value */
    }
#endif /* STM32H7RS */

    return ( retState );
}


/**
 * \brief Releases an instance: RCC reset (no clear of LPTIM_CR.ENABLE, erratum AB#2436), interrupt and
 *        wake-up line disabled, kernel clock released, run-time state cleared
 *
 * \param periphId [in] : Instance to release (its clock source and wake-up state are used).
 */
static void LpTim_Release( lpTim_PeriphId_t periphId )
{
    const rcc_PeriphId_t rccId = lpTim_ClkSrcInfo[ lpTim_State[periphId].ClkSrc ].RccId;

    ( void )Rcc_Set_ResetActive( rccId );
    ( void )Rcc_Set_ResetInactive( rccId );
    ( void )Nvic_Set_PeriphIrq_Inactive( lpTim_PeriphIrq[periphId] );

    if( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].WakeupCapable )
    {
        ( void )Exti_Set_LineInactive( lpTim_WakeupLine[periphId] );
    }
    else
    {
        /* No wake-up line was enabled for the instance */
    }

    ( void )Rcc_Set_PeriphInactive( rccId );

    lpTim_State[periphId].Used          = LPTIM_FUNCTION_INACTIVE;
    lpTim_State[periphId].Running       = LPTIM_FUNCTION_INACTIVE;
    lpTim_State[periphId].WakeupCapable = LPTIM_FUNCTION_INACTIVE;
    lpTim_State[periphId].RegImage      = lpTim_ResetImage;

    for( uint32_t eventId = 0u; LPTIM_EVENT_CNT > eventId; eventId++ )
    {
        lpTim_State[periphId].EventCbk[eventId] = LPTIM_NULL_PTR;
    }
}


/**
 * \brief Tells whether an instance has an event
 *
 * \param periphId [in] : Instance to check.
 * \param eventId  [in] : Event to check.
 *
 * \return LPTIM_FUNCTION_ACTIVE for the update, the compare 1 and the trigger event of every instance,
 *         the channel events (compare 2, capture, over-capture) of an instance with channels and the
 *         direction events of an instance with the encoder mode; LPTIM_FUNCTION_INACTIVE otherwise.
 */
static lpTim_FunctionState_t LpTim_Event_IsAvailable( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId )
{
    lpTim_FunctionState_t retState = LPTIM_FUNCTION_INACTIVE;

    if( ( LPTIM_PERIPH_CNT <= periphId ) ||
        ( LPTIM_EVENT_CNT  <= eventId  )    )
    {
        /* Invalid instance or event */
        retState = LPTIM_FUNCTION_INACTIVE;
    }
    else if( ( LPTIM_EVENT_COMPARE_2     == eventId ) ||
             ( LPTIM_EVENT_CAPTURE_1     == eventId ) ||
             ( LPTIM_EVENT_CAPTURE_2     == eventId ) ||
             ( LPTIM_EVENT_OVERCAPTURE_1 == eventId ) ||
             ( LPTIM_EVENT_OVERCAPTURE_2 == eventId )    )
    {
        retState = lpTim_Features[periphId].Channels;
    }
    else if( ( LPTIM_EVENT_DIRECTION_UP   == eventId ) ||
             ( LPTIM_EVENT_DIRECTION_DOWN == eventId )    )
    {
        retState = lpTim_Features[periphId].Encoder;
    }
    else
    {
        /* Update, compare 1 and trigger: every instance */
        retState = LPTIM_FUNCTION_ACTIVE;
    }

    return ( retState );
}


/**
 * \brief Interrupt enable bit mask of an event (LPTIM_DIER, LPTIM_IER of the older LPTIM),
 *        LPTIM_EVENT_NO_BIT for an event the instance does not have
 */
static uint32_t LpTim_Event_DierBit( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId )
{
    static const uint32_t dierBit[ LPTIM_EVENT_CNT ] =
    {
#if defined(STM32H7RS)
        LPTIM_DIER_UEIE     , /**< LPTIM_EVENT_UPDATE          */
        LPTIM_DIER_CC1IE    , /**< LPTIM_EVENT_COMPARE_1       */
        LPTIM_DIER_CC2IE    , /**< LPTIM_EVENT_COMPARE_2       */
        LPTIM_DIER_CC1IE    , /**< LPTIM_EVENT_CAPTURE_1       */
        LPTIM_DIER_CC2IE    , /**< LPTIM_EVENT_CAPTURE_2       */
        LPTIM_DIER_EXTTRIGIE, /**< LPTIM_EVENT_TRIGGER         */
        LPTIM_DIER_UPIE     , /**< LPTIM_EVENT_DIRECTION_UP    */
        LPTIM_DIER_DOWNIE   , /**< LPTIM_EVENT_DIRECTION_DOWN  */
        LPTIM_DIER_CC1OIE   , /**< LPTIM_EVENT_OVERCAPTURE_1   */
        LPTIM_DIER_CC2OIE     /**< LPTIM_EVENT_OVERCAPTURE_2   */
#else
        LPTIM_IER_ARRMIE    , /**< LPTIM_EVENT_UPDATE (auto-reload match) */
        LPTIM_IER_CMPMIE    , /**< LPTIM_EVENT_COMPARE_1 (compare match)  */
        LPTIM_EVENT_NO_BIT  , /**< LPTIM_EVENT_COMPARE_2                  */
        LPTIM_EVENT_NO_BIT  , /**< LPTIM_EVENT_CAPTURE_1                  */
        LPTIM_EVENT_NO_BIT  , /**< LPTIM_EVENT_CAPTURE_2                  */
        LPTIM_IER_EXTTRIGIE , /**< LPTIM_EVENT_TRIGGER                    */
        LPTIM_IER_UPIE      , /**< LPTIM_EVENT_DIRECTION_UP               */
        LPTIM_IER_DOWNIE    , /**< LPTIM_EVENT_DIRECTION_DOWN             */
        LPTIM_EVENT_NO_BIT  , /**< LPTIM_EVENT_OVERCAPTURE_1              */
        LPTIM_EVENT_NO_BIT    /**< LPTIM_EVENT_OVERCAPTURE_2              */
#endif /* STM32H7RS */
    };
    const lpTim_FunctionState_t available = LpTim_Event_IsAvailable( periphId, eventId );
    uint32_t                    retValue  = LPTIM_EVENT_NO_BIT;

    if( LPTIM_FUNCTION_ACTIVE == available )
    {
        retValue = dierBit[eventId];
    }
    else
    {
        retValue = LPTIM_EVENT_NO_BIT;
    }

    return ( retValue );
}


/**
 * \brief ISR status bit mask of an event (flag and clear bit, same position in ISR and ICR),
 *        LPTIM_EVENT_NO_BIT for an event the instance does not have
 */
static uint32_t LpTim_Event_IsrBit( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId )
{
    static const uint32_t isrBit[ LPTIM_EVENT_CNT ] =
    {
#if defined(STM32H7RS)
        LPTIM_ISR_UE      , /**< LPTIM_EVENT_UPDATE          */
        LPTIM_ISR_CC1IF   , /**< LPTIM_EVENT_COMPARE_1       */
        LPTIM_ISR_CC2IF   , /**< LPTIM_EVENT_COMPARE_2       */
        LPTIM_ISR_CC1IF   , /**< LPTIM_EVENT_CAPTURE_1       */
        LPTIM_ISR_CC2IF   , /**< LPTIM_EVENT_CAPTURE_2       */
        LPTIM_ISR_EXTTRIG , /**< LPTIM_EVENT_TRIGGER         */
        LPTIM_ISR_UP      , /**< LPTIM_EVENT_DIRECTION_UP    */
        LPTIM_ISR_DOWN    , /**< LPTIM_EVENT_DIRECTION_DOWN  */
        LPTIM_ISR_CC1OF   , /**< LPTIM_EVENT_OVERCAPTURE_1   */
        LPTIM_ISR_CC2OF     /**< LPTIM_EVENT_OVERCAPTURE_2   */
#else
        LPTIM_ISR_ARRM    , /**< LPTIM_EVENT_UPDATE (auto-reload match) */
        LPTIM_ISR_CMPM    , /**< LPTIM_EVENT_COMPARE_1 (compare match)  */
        LPTIM_EVENT_NO_BIT, /**< LPTIM_EVENT_COMPARE_2                  */
        LPTIM_EVENT_NO_BIT, /**< LPTIM_EVENT_CAPTURE_1                  */
        LPTIM_EVENT_NO_BIT, /**< LPTIM_EVENT_CAPTURE_2                  */
        LPTIM_ISR_EXTTRIG , /**< LPTIM_EVENT_TRIGGER                    */
        LPTIM_ISR_UP      , /**< LPTIM_EVENT_DIRECTION_UP               */
        LPTIM_ISR_DOWN    , /**< LPTIM_EVENT_DIRECTION_DOWN             */
        LPTIM_EVENT_NO_BIT, /**< LPTIM_EVENT_OVERCAPTURE_1              */
        LPTIM_EVENT_NO_BIT  /**< LPTIM_EVENT_OVERCAPTURE_2              */
#endif /* STM32H7RS */
    };
    const lpTim_FunctionState_t available = LpTim_Event_IsAvailable( periphId, eventId );
    uint32_t                    retValue  = LPTIM_EVENT_NO_BIT;

    if( LPTIM_FUNCTION_ACTIVE == available )
    {
        retValue = isrBit[eventId];
    }
    else
    {
        retValue = LPTIM_EVENT_NO_BIT;
    }

    return ( retValue );
}


/**
 * \brief Common interrupt dispatch of an instance: calls the callback of every pending and
 *        enabled event, updates the direction for the direction events, then clears its flag.
 *
 * \note Device erratum "Device may remain stuck in LPTIM interrupt when clearing event flag" (ES0392
 *       2.17.2, ES0445 2.17.2, ES0478 2.12.2, ES0491 2.15.2, AB#2436): only the flags of the enabled
 *       events are cleared, in the interrupt routine.
 *
 * \param periphId [in] : Instance whose interrupt is serviced.
 */
static void LpTim_Isr_Common( lpTim_PeriphId_t periphId )
{
    uint32_t statusReg = LpTim_Get_RegVal( periphId, LPTIM_REG_ISR, LPTIM_REG_MASK_ALL );
    uint32_t enableReg = LpTim_Get_RegVal( periphId, LPTIM_REG_DIER, LPTIM_REG_MASK_ALL );

    for( uint32_t eventId = 0u; LPTIM_EVENT_CNT > eventId; eventId++ )
    {
        uint32_t isrBit  = LpTim_Event_IsrBit( periphId, (lpTim_EventId_t)eventId );
        uint32_t dierBit = LpTim_Event_DierBit( periphId, (lpTim_EventId_t)eventId );

        if( ( LPTIM_EVENT_NO_BIT != ( statusReg & isrBit  ) ) &&
            ( LPTIM_EVENT_NO_BIT != ( enableReg & dierBit ) )    )
        {
            if( LPTIM_EVENT_DIRECTION_UP == eventId )
            {
                lpTim_State[periphId].Direction = LPTIM_DIRECTION_UP;
            }
            else if( LPTIM_EVENT_DIRECTION_DOWN == eventId )
            {
                lpTim_State[periphId].Direction = LPTIM_DIRECTION_DOWN;
            }
            else
            {
                /* Not a direction event */
            }

            if( LPTIM_NULL_PTR != lpTim_State[periphId].EventCbk[eventId] )
            {
                lpTim_State[periphId].EventCbk[eventId]();
            }
            else
            {
                /* No callback registered for this event */
            }

            LpTim_Set_RegBit( periphId, LPTIM_REG_ICR, isrBit );
        }
        else
        {
            /* Event not pending or not enabled, no action required */
        }
    }

    __DSB();
}


#if defined(LPTIM1)
static void LpTim_Isr_Lptim1( void )
{
    LpTim_Isr_Common( LPTIM_PERIPH_1 );
}
#endif
#if defined(LPTIM2)
static void LpTim_Isr_Lptim2( void )
{
    LpTim_Isr_Common( LPTIM_PERIPH_2 );
}
#endif
#if defined(LPTIM3)
static void LpTim_Isr_Lptim3( void )
{
    LpTim_Isr_Common( LPTIM_PERIPH_3 );
}
#endif
#if defined(LPTIM4)
static void LpTim_Isr_Lptim4( void )
{
    LpTim_Isr_Common( LPTIM_PERIPH_4 );
}
#endif
#if defined(LPTIM5)
static void LpTim_Isr_Lptim5( void )
{
    LpTim_Isr_Common( LPTIM_PERIPH_5 );
}
#endif

/* ========================= EXPORTED FUNCTIONS =============================== */

/* --------------------------- Module management ----------------------------- */

/**
 * \brief Reads the version of the module
 *
 * \return Version of the module (major, minor, patch).
 */
lpTim_ModuleVersion_t LpTim_Get_ModuleVersion( void )
{
    lpTim_ModuleVersion_t moduleVersion;

    moduleVersion.Major = LPTIM_MODULE_VERSION_MAJOR;
    moduleVersion.Minor = LPTIM_MODULE_VERSION_MINOR;
    moduleVersion.Patch = LPTIM_MODULE_VERSION_PATCH;

    return ( moduleVersion );
}


/**
 * \brief Configures an LPTIM instance and leaves it stopped
 *
 * \note The kernel clock prescaler chosen for the requested period is kept fixed for the
 *       lifetime of the instance: \ref LpTim_Set_Period can only move the auto-reload value
 *       within the resolution range it defines.
 *
 * \note The clock source must be one of the instance (LPTIM_CLK_SRC_LPTIMx_...), the encoder mode
 *       is accepted only on an instance that has it (LPTIM1 / LPTIM2 of the classic lines, LPTIM1 ..
 *       LPTIM3 of STM32H7R / STM32H7S). For a clock source that runs in Stop mode (LSE, LSI, per_ck)
 *       the direct EXTI wake-up line of the instance is enabled. The instance is reset by the RCC and
 *       configured (\ref LpTim_Restore_Config), it stays enabled and stopped.
 *
 * \param lpTimConfig [in] : Configuration of the instance.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Init( const lpTim_Config_t * const lpTimConfig )
{
    lpTim_RequestState_t  retState  = LPTIM_REQUEST_ERROR;
    lpTim_PeriphId_t      periphId  = LPTIM_PERIPH_CNT;
    lpTim_FunctionState_t modeState = LPTIM_FUNCTION_INACTIVE;
    rcc_PeriphId_t        rccId     = RCC_PERIPH_ID_CNT;
    rcc_FreqHz_t          clkFreqHz = 0u;
    rcc_RequestState_t    rccState  = RCC_REQUEST_ERROR;
    exti_RequestState_t   extiState = EXTI_REQUEST_ERROR;
    uint32_t              prescReg  = 0u;
    lpTim_Counter_t       arrValue  = 0u;
    lpTim_RegValue_t      cfgrValue = 0u;
    uint32_t              enableBit = 0u;

    if( ( LPTIM_NULL_PTR        != lpTimConfig                                    ) &&
        ( LPTIM_PERIPH_CNT      >  lpTimConfig->PeriphId                          ) &&
        ( LPTIM_CLK_SRC_CNT     >  lpTimConfig->ClkSrc                            ) &&
        ( LPTIM_MODE_CNT        >  lpTimConfig->Mode                              ) &&
        ( LPTIM_START_CNT       >  lpTimConfig->StartMode                         ) &&
        ( LPTIM_POLARITY_CNT    >  lpTimConfig->Trigger.Polarity                  ) &&
        ( LPTIM_FILTER_CNT      >  lpTimConfig->Trigger.Filter                    ) &&
        ( LPTIM_FUNCTION_ACTIVE != lpTim_State[lpTimConfig->PeriphId].Used        ) &&
        ( lpTimConfig->PeriphId == lpTim_ClkSrcInfo[lpTimConfig->ClkSrc].PeriphId )    )
    {
        if( LPTIM_MODE_ENCODER == lpTimConfig->Mode )
        {
            modeState = lpTim_Features[lpTimConfig->PeriphId].Encoder;
        }
        else
        {
            modeState = LPTIM_FUNCTION_ACTIVE;
        }
    }
    else
    {
        /* Invalid parameter, a clock source of another instance or the instance is already used */
        modeState = LPTIM_FUNCTION_INACTIVE;
    }

    if( LPTIM_FUNCTION_ACTIVE == modeState )
    {
        /* The clock source is kept before the clock is requested: the release of a failed
         * initialization uses it */
        periphId                     = lpTimConfig->PeriphId;
        lpTim_State[periphId].ClkSrc = lpTimConfig->ClkSrc;
        rccId                        = lpTim_ClkSrcInfo[lpTimConfig->ClkSrc].RccId;
        rccState                     = Rcc_Set_PeriphActive( rccId );
    }
    else
    {
        /* Invalid configuration or the encoder mode on an instance without it, nothing is done */
        rccState = RCC_REQUEST_ERROR;
    }

    if( RCC_REQUEST_OK == rccState )
    {
        rccState = Rcc_Get_PeriphClk( rccId, &clkFreqHz );
    }
    else
    {
        /* The kernel clock was not enabled, nothing else is done */
    }

    if( RCC_REQUEST_OK == rccState )
    {
        lpTim_State[periphId].ClkFreqHz = (lpTim_Frequency_Hz_t)clkFreqHz;
        retState = LpTim_CalcPrescaler( periphId, lpTimConfig->Period, &prescReg, &arrValue );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    if( LPTIM_REQUEST_OK == retState )
    {
        cfgrValue = ( prescReg << LPTIM_CFGR_PRESC_Pos ) | LPTIM_CFGR_PRELOAD;

        if( LPTIM_MODE_PULSE_COUNTER == lpTimConfig->Mode )
        {
            cfgrValue |= LPTIM_CFGR_CKSEL;
        }
        else
        {
            /* Internal kernel clock, CKSEL stays 0 */
        }

        if( LPTIM_MODE_ENCODER == lpTimConfig->Mode )
        {
            cfgrValue |= LPTIM_CFGR_ENC;
        }
        else
        {
            /* Not the encoder mode, ENC stays 0 */
        }

        if( LPTIM_FUNCTION_ACTIVE == lpTimConfig->Trigger.TriggerActive )
        {
            cfgrValue |= LPTIM_CFGR_TRGFLT & ( (uint32_t)lpTimConfig->Trigger.Filter << LPTIM_CFGR_TRGFLT_Pos );

            if( LPTIM_POLARITY_HIGH == lpTimConfig->Trigger.Polarity )
            {
                cfgrValue |= LPTIM_CFGR_TRIGEN_0;
            }
            else
            {
                cfgrValue |= LPTIM_CFGR_TRIGEN_1;
            }
        }
        else
        {
            /* External trigger disabled, TRIGEN stays 0 */
        }

        lpTim_State[periphId].RegImage      = lpTim_ResetImage;
        lpTim_State[periphId].RegImage.Cfgr = cfgrValue;
        lpTim_State[periphId].RegImage.Arr  = arrValue;

        retState = LpTim_Restore_Config( periphId );
    }
    else
    {
        /* Prescaler / ARR do not fit the requested period, nothing is configured */
    }

    if( LPTIM_REQUEST_OK == retState )
    {
        lpTim_State[periphId].WakeupCapable = lpTim_ClkSrcInfo[lpTimConfig->ClkSrc].Wakeup;

        if( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].WakeupCapable )
        {
            extiState = Exti_Set_LineActive( lpTim_WakeupLine[periphId], &lpTim_WakeupLineConfig );
        }
        else
        {
            /* The source stops in Stop mode, no wake-up line is needed */
            extiState = EXTI_REQUEST_OK;
        }

        enableBit = LpTim_Get_RegBit( periphId, LPTIM_REG_CR, LPTIM_CR_ENABLE );

        if( ( EXTI_REQUEST_OK == extiState ) &&
            ( LPTIM_CR_ENABLE == enableBit )    )
        {
            ( void )Nvic_Set_PeriphIrq_Handler( lpTim_PeriphIrq[periphId], lpTim_IsrHandler[periphId] );
            ( void )Nvic_Set_PeriphIrq_Prio( lpTim_PeriphIrq[periphId], lpTimConfig->IrqPrio );
            ( void )Nvic_Set_PeriphIrq_Active( lpTim_PeriphIrq[periphId] );

            lpTim_State[periphId].Used      = LPTIM_FUNCTION_ACTIVE;
            lpTim_State[periphId].Running   = LPTIM_FUNCTION_INACTIVE;
            lpTim_State[periphId].Mode      = lpTimConfig->Mode;
            lpTim_State[periphId].StartMode = lpTimConfig->StartMode;
            lpTim_State[periphId].Direction = LPTIM_DIRECTION_UP;
            lpTim_State[periphId].EventCbk[LPTIM_EVENT_UPDATE] = lpTimConfig->Callback;

            for( uint32_t channelId = 0u; LPTIM_CHANNEL_CNT > channelId; channelId++ )
            {
                lpTim_State[periphId].ChannelMode[channelId] = LPTIM_CHANNEL_MODE_CNT;
            }

            retState = LPTIM_REQUEST_OK;
        }
        else
        {
            retState = LPTIM_REQUEST_ERROR;
        }
    }
    else
    {
        /* The reset or a write confirmation failed, nothing else is done */
    }

    if( ( LPTIM_REQUEST_OK != retState ) &&
        ( LPTIM_PERIPH_CNT >  periphId )    )
    {
        LpTim_Release( periphId );
    }
    else
    {
        /* Initialization succeeded or nothing was requested, no clean-up required */
    }

    return ( retState );
}


/**
 * \brief Stops and deinitializes an LPTIM instance
 *
 * The instance is reset by the RCC (LPTIM_CR.ENABLE is never cleared, erratum AB#2436), its
 * interrupt and wake-up line are disabled and its kernel clock is released. An instance that is
 * not initialized is left untouched.
 *
 * \param periphId [in] : Instance to deinitialize.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Deinit( lpTim_PeriphId_t periphId )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( LPTIM_PERIPH_CNT > periphId )
    {
        if( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )
        {
            LpTim_Release( periphId );
        }
        else
        {
            /* The instance is not initialized, nothing to release */
        }

        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Periodic task of the module
 *
 * Updates the cached direction of every initialized instance without an enabled interrupt from
 * the sticky LPTIM_ISR_UP / LPTIM_ISR_DOWN flags and clears them, so \ref LpTim_Get_EncoderDirection
 * reflects the hardware in the POLL data handling mode. With an interrupt of the instance enabled
 * the flags are left to the interrupt (the direction events update the direction): device erratum
 * "Device may remain stuck in LPTIM interrupt when clearing event flag" (AB#2436), no flag is
 * cleared outside the interrupt routine of an instance in the interrupt mode.
 */
void LpTim_Task( void )
{
    for( uint32_t periphIdx = 0u; LPTIM_PERIPH_CNT > periphIdx; periphIdx++ )
    {
        lpTim_PeriphId_t periphId = (lpTim_PeriphId_t)periphIdx;

        if( ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used          ) &&
            ( LPTIM_REG_CLEAR       == lpTim_State[periphId].RegImage.Dier )    )
        {
            uint32_t statusReg = LpTim_Get_RegVal( periphId, LPTIM_REG_ISR, ( LPTIM_ISR_UP | LPTIM_ISR_DOWN ) );

            if( 0u != ( statusReg & LPTIM_ISR_UP ) )
            {
                lpTim_State[periphId].Direction = LPTIM_DIRECTION_UP;
                LpTim_Set_RegBit( periphId, LPTIM_REG_ICR, LPTIM_ISR_UP );
            }
            else
            {
                /* No new "up" direction event */
            }

            if( 0u != ( statusReg & LPTIM_ISR_DOWN ) )
            {
                lpTim_State[periphId].Direction = LPTIM_DIRECTION_DOWN;
                LpTim_Set_RegBit( periphId, LPTIM_REG_ICR, LPTIM_ISR_DOWN );
            }
            else
            {
                /* No new "down" direction event */
            }
        }
        else
        {
            /* Instance not initialized or in the interrupt mode, nothing to update */
        }
    }
}


/**
 * \brief Reads the default configuration of an instance
 *
 * \param lpTimConfig [out] : Default configuration (time base mode, the first available clock
 *        source, no trigger, continuous start mode, no callback, the lowest interrupt priority).
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Get_DefaultConfig( lpTim_Config_t * const lpTimConfig )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( LPTIM_NULL_PTR != lpTimConfig )
    {
        lpTimConfig->PeriphId              = LPTIM_PERIPH_1;
        lpTimConfig->ClkSrc                = (lpTim_ClkSource_t)0u;
        lpTimConfig->Mode                  = LPTIM_MODE_TIMEBASE;
        lpTimConfig->Period                = 0u;
        lpTimConfig->StartMode             = LPTIM_START_CONTINUOUS;
        lpTimConfig->Trigger.TriggerActive = LPTIM_FUNCTION_INACTIVE;
        lpTimConfig->Trigger.Polarity      = LPTIM_POLARITY_HIGH;
        lpTimConfig->Trigger.Filter        = LPTIM_FILTER_NONE;
        lpTimConfig->Callback              = LPTIM_NULL_PTR;
        lpTimConfig->IrqPrio               = (lpTim_IrqPrio_t)0u;

        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}

/* ------------------------------ Run control --------------------------------- */

/**
 * \brief Starts a configured and stopped LPTIM instance
 *
 * \param periphId  [in] : Instance to start.
 * \param startMode [in] : Continuous or single (one-shot) counting.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_Start( lpTim_PeriphId_t periphId, lpTim_StartMode_t startMode )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( ( LPTIM_PERIPH_CNT      >  periphId                      ) &&
        ( LPTIM_START_CNT       >  startMode                     ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used    ) &&
        ( LPTIM_FUNCTION_ACTIVE != lpTim_State[periphId].Running )    )
    {
        if( LPTIM_START_CONTINUOUS == startMode )
        {
            LpTim_Set_RegBit( periphId, LPTIM_REG_CR, LPTIM_CR_CNTSTRT );
        }
        else
        {
            LpTim_Set_RegBit( periphId, LPTIM_REG_CR, LPTIM_CR_SNGSTRT );
        }

        lpTim_State[periphId].StartMode = startMode;
        lpTim_State[periphId].Running   = LPTIM_FUNCTION_ACTIVE;
        retState                        = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Stops a running LPTIM instance
 *
 * \note The instance is not disabled by clearing LPTIM_CR.ENABLE (device erratum "Device may remain
 *       stuck in LPTIM interrupt when entering Stop mode", AB#2436): it is reset by the RCC and its
 *       configuration is written again (period, prescaler, channels, trigger, enabled events). The
 *       counter starts from 0 at the next \ref LpTim_Set_Start, the callbacks are kept.
 *
 * \param periphId [in] : Instance to stop.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_Stop( lpTim_PeriphId_t periphId )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        retState                      = LpTim_Restore_Config( periphId );
        lpTim_State[periphId].Running = LPTIM_FUNCTION_INACTIVE;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Reads the run state of an LPTIM instance
 *
 * \param periphId [in]  : Instance to query.
 * \param runState [out] : LPTIM_FUNCTION_ACTIVE while the instance is running.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Get_State( lpTim_PeriphId_t periphId, lpTim_FunctionState_t * const runState )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_NULL_PTR        != runState                   ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        *runState = lpTim_State[periphId].Running;
        retState  = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Configures, in one call, a one-shot timeout and starts the instance
 *
 * \param periphId [in] : Instance already initialized (stopped).
 * \param timeout  [in] : Requested timeout in us.
 * \param callback [in] : Callback called from the interrupt at the timeout.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_Timeout( lpTim_PeriphId_t periphId,
                                        lpTim_Period_us_t timeout,
                                        lpTim_Callback_t callback )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    retState = LpTim_Set_Period( periphId, timeout );

    if( LPTIM_REQUEST_OK == retState )
    {
        retState = LpTim_Set_IrqCallback( periphId, LPTIM_EVENT_UPDATE, callback );
    }
    else
    {
        /* Period does not fit the instance's resolution, nothing else is done */
    }

    if( LPTIM_REQUEST_OK == retState )
    {
        retState = LpTim_Set_IrqActive( periphId, LPTIM_EVENT_UPDATE );
    }
    else
    {
        /* Callback registration failed, nothing else is done */
    }

    if( LPTIM_REQUEST_OK == retState )
    {
        retState = LpTim_Set_Start( periphId, LPTIM_START_SINGLE );
    }
    else
    {
        /* Event activation failed, the instance is not started */
    }

    return ( retState );
}

/* ------------------------------- Time base ----------------------------------- */

/**
 * \brief Changes the period of an instance
 *
 * \param periphId [in] : Instance to configure.
 * \param period   [in] : Requested period in us.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_Period( lpTim_PeriphId_t periphId, lpTim_Period_us_t period )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    lpTim_Counter_t      arrValue = 0u;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        retState = LpTim_CalcArrFixedPrescaler( periphId, period, &arrValue );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    if( LPTIM_REQUEST_OK == retState )
    {
        retState = LpTim_Reg_Set_ArrConfirmed( periphId, arrValue );
    }
    else
    {
        /* Instance not initialized or the period does not fit, nothing is written */
    }

    return ( retState );
}


/**
 * \brief Reads the achieved period of an instance
 *
 * \param periphId [in]  : Instance to query.
 * \param period   [out] : Achieved period in us.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Get_Period( lpTim_PeriphId_t periphId, lpTim_Period_us_t * const period )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    uint32_t             arrValue = 0u;
    uint32_t             prescReg = 0u;
    uint64_t             periodUs = 0u;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_NULL_PTR        != period                     ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        arrValue = LpTim_Get_RegVal( periphId, LPTIM_REG_ARR, LPTIM_COUNTER_MAX );
        prescReg = LpTim_Get_RegVal( periphId, LPTIM_REG_CFGR, LPTIM_CFGR_PRESC ) >> LPTIM_CFGR_PRESC_Pos;

        periodUs = ( ( (uint64_t)arrValue + 1u ) * ( (uint64_t)1u << prescReg ) *
                     (uint64_t)LPTIM_US_PER_SECOND ) / lpTim_State[periphId].ClkFreqHz;

        *period  = (lpTim_Period_us_t)periodUs;
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Reads the current counter value of an instance
 *
 * The counter is read until two consecutive reads agree (asynchronous clock domain).
 *
 * \param periphId [in]  : Instance to query.
 * \param counter  [out] : Current counter value.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Get_Counter( lpTim_PeriphId_t periphId, lpTim_Counter_t * const counter )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    uint32_t             previous = 0u;
    uint32_t             current  = 1u;
    uint8_t              agreed   = 0u;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_NULL_PTR        != counter                    ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        previous = LpTim_Get_RegVal( periphId, LPTIM_REG_CNTR, LPTIM_COUNTER_MAX );

        for( uint32_t idx = 0u;
             ( LPTIM_REG_WAIT_LIMIT > idx    ) &&
             ( 0u                   == agreed )    ;
             idx++ )
        {
            current = LpTim_Get_RegVal( periphId, LPTIM_REG_CNTR, LPTIM_COUNTER_MAX );

            if( current == previous )
            {
                agreed = 1u;
            }
            else
            {
                previous = current;
            }
        }

        *counter = (lpTim_Counter_t)current;
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Reads the kernel clock frequency used by an instance
 *
 * \param periphId [in]  : Instance to query.
 * \param clkFreq  [out] : Kernel clock frequency in Hz (before the instance's own prescaler).
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Get_ClkFrequency( lpTim_PeriphId_t periphId, lpTim_Frequency_Hz_t * const clkFreq )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_NULL_PTR        != clkFreq                    ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        *clkFreq = lpTim_State[periphId].ClkFreqHz;
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Configures the repetition counter (burst of additional periods) of an instance
 *
 * \note The older LPTIM of the classic STM32H7 lines has no repetition counter: the function returns
 *       an error there.
 *
 * \note STM32H7R / STM32H7S, device erratum "ARRM and CMPM flags are not set when APB clock is slower
 *       than kernel clock" (ES0596 2.12.2, AB#2436): in the one-shot mode with an odd repetition value
 *       LPTIM_ARR and LPTIM_CCRx shall be at least the kernel clock / (2 x APB clock).
 *
 * \param periphId   [in] : Instance to configure.
 * \param repetition [in] : Number of additional periods before the update event.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_Repetition( lpTim_PeriphId_t periphId, lpTim_Repetition_t repetition )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

#if defined(STM32H7RS)
    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        retState = LpTim_Reg_Set_RcrConfirmed( periphId, repetition );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }
#else
    ( void )periphId;
    ( void )repetition;

    /* The older LPTIM has no repetition counter */
    retState = LPTIM_REQUEST_ERROR;
#endif /* STM32H7RS */

    return ( retState );
}

/* -------------------------------- Channels ------------------------------------ */

/**
 * \brief Configures a channel of an instance (PWM, output compare or input capture)
 *
 * \note The configuration is written by the reset and restore of the instance (LPTIM_CCMR1 of the
 *       instances with channels, LPTIM_CFGR.WAVPOL of the single output): the call is rejected with
 *       an error while the instance is running.
 *
 * \note The single output of the older LPTIM and of LPTIM4 / LPTIM5 of STM32H7R / STM32H7S is the
 *       channel 1 in the PWM or output compare mode; the channel 2 and the input capture return an
 *       error there.
 *
 * \param periphId      [in] : Instance of the channel.
 * \param channelId     [in] : Channel to configure.
 * \param channelConfig [in] : Configuration of the channel.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_ChannelConfig( lpTim_PeriphId_t periphId,
                                              lpTim_ChannelId_t channelId,
                                              const lpTim_ChannelConfig_t * const channelConfig )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( ( LPTIM_PERIPH_CNT       >  periphId                      ) &&
        ( LPTIM_CHANNEL_CNT      >  channelId                     ) &&
        ( LPTIM_NULL_PTR         != channelConfig                 ) &&
        ( LPTIM_CHANNEL_MODE_CNT >  channelConfig->Mode           ) &&
        ( LPTIM_POLARITY_CNT     >  channelConfig->Polarity       ) &&
        ( LPTIM_FILTER_CNT       >  channelConfig->InputFilter    ) &&
        ( LPTIM_FUNCTION_ACTIVE  == lpTim_State[periphId].Used    ) &&
        ( LPTIM_FUNCTION_ACTIVE  != lpTim_State[periphId].Running )    )
    {
#if defined(STM32H7RS)
        if( LPTIM_FUNCTION_ACTIVE == lpTim_Features[periphId].Channels )
        {
            retState = LpTim_Set_ChannelCcmr( periphId, channelId, channelConfig );
        }
        else
        {
            retState = LpTim_Set_SingleOutput( periphId, channelId, channelConfig );
        }
#else
        retState = LpTim_Set_SingleOutput( periphId, channelId, channelConfig );
#endif /* STM32H7RS */
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    if( LPTIM_REQUEST_OK == retState )
    {
        lpTim_State[periphId].ChannelMode[channelId] = channelConfig->Mode;
    }
    else
    {
        /* The channel keeps its previous mode */
    }

    return ( retState );
}


/**
 * \brief Changes the duty cycle of a PWM channel
 *
 * \note Channels (STM32H7R / STM32H7S LPTIM1 .. LPTIM3): LPTIM_CCRx = duty x (ARR + 1). Single output:
 *       LPTIM_CMP = ARR - duty x (ARR + 1), the active part limited to 1 .. ARR counter steps (\ref
 *       LpTim_Calc_SingleOutputCmp, device erratum "LPTIM events and PWM output are delayed by one kernel
 *       clock cycle", AB#2436: no 0 % / 100 %).
 *
 * \param periphId  [in] : Instance of the channel.
 * \param channelId [in] : Channel configured in the LPTIM_CHANNEL_PWM mode.
 * \param duty      [in] : Requested duty cycle in 0.1 %.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_PwmDuty( lpTim_PeriphId_t periphId,
                                        lpTim_ChannelId_t channelId,
                                        lpTim_Duty_permille_t duty )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    lpTim_Counter_t      arrValue = 0u;
    lpTim_Counter_t      ccrValue = 0u;

    if( ( LPTIM_PERIPH_CNT        >  periphId                                     ) &&
        ( LPTIM_CHANNEL_CNT       >  channelId                                    ) &&
        ( LPTIM_DUTY_PERMILLE_MAX >= duty                                         ) &&
        ( LPTIM_FUNCTION_ACTIVE   == lpTim_State[periphId].Used                   ) &&
        ( LPTIM_CHANNEL_PWM       == lpTim_State[periphId].ChannelMode[channelId] )    )
    {
        arrValue = (lpTim_Counter_t)LpTim_Get_RegVal( periphId, LPTIM_REG_ARR, LPTIM_COUNTER_MAX );

#if defined(STM32H7RS)
        if( LPTIM_FUNCTION_ACTIVE == lpTim_Features[periphId].Channels )
        {
            ccrValue = (lpTim_Counter_t)( ( (uint64_t)duty * ( (uint64_t)arrValue + 1u ) ) / LPTIM_DUTY_PERMILLE_MAX );
        }
        else
        {
            ccrValue = LpTim_Calc_SingleOutputCmp( arrValue, duty );
        }
#else
        ccrValue = LpTim_Calc_SingleOutputCmp( arrValue, duty );
#endif /* STM32H7RS */

        retState = LpTim_Reg_Set_CcrConfirmed( periphId, channelId, ccrValue );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Reads the last captured value of an input capture channel
 *
 * \note Only the instances with channels (STM32H7R / STM32H7S LPTIM1 .. LPTIM3) have the input
 *       capture; the function returns an error for the others.
 *
 * \param periphId  [in]  : Instance of the channel.
 * \param channelId [in]  : Channel configured in the LPTIM_CHANNEL_INPUT_CAPTURE mode.
 * \param capture   [out] : Last captured counter value.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Get_Capture( lpTim_PeriphId_t periphId,
                                        lpTim_ChannelId_t channelId,
                                        lpTim_Counter_t * const capture )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    lpTim_RegId_t        ccrReg   = LPTIM_REG_CCR1;

    if( ( LPTIM_PERIPH_CNT            >  periphId                                     ) &&
        ( LPTIM_CHANNEL_CNT           >  channelId                                    ) &&
        ( LPTIM_NULL_PTR              != capture                                      ) &&
        ( LPTIM_FUNCTION_ACTIVE       == lpTim_State[periphId].Used                   ) &&
        ( LPTIM_CHANNEL_INPUT_CAPTURE == lpTim_State[periphId].ChannelMode[channelId] )    )
    {
#if defined(STM32H7RS)
        if( LPTIM_CHANNEL_2 == channelId )
        {
            ccrReg = LPTIM_REG_CCR2;
        }
        else
        {
            /* Channel 1, LPTIM_CCR1 */
        }
#endif /* STM32H7RS */

        *capture = (lpTim_Counter_t)LpTim_Get_RegVal( periphId, ccrReg, LPTIM_COUNTER_MAX );
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}

/* ---------------------------- Trigger and inputs ------------------------------- */

/**
 * \brief Configures the external trigger (start condition) of an instance
 *
 * \note The trigger source is the instance's external trigger pin (lpTim_TriggerPin_t);
 *       selecting an internal trigger source (another instance's output) is not part of
 *       this version, the CFGR.TRIGSEL field is kept at its reset value (external pin).
 *
 * \note The configuration register (CFGR) is written by the reset and restore of the instance
 *       (only with the instance disabled): the call is rejected with an error while the instance
 *       is running.
 *
 * \param periphId      [in] : Instance to configure.
 * \param triggerConfig [in] : Trigger configuration.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_Trigger( lpTim_PeriphId_t periphId,
                                        const lpTim_TriggerConfig_t * const triggerConfig )
{
    lpTim_RequestState_t retState  = LPTIM_REQUEST_ERROR;
    lpTim_RegValue_t     cfgrValue = 0u;

    if( ( LPTIM_PERIPH_CNT      >  periphId                      ) &&
        ( LPTIM_NULL_PTR        != triggerConfig                 ) &&
        ( LPTIM_POLARITY_CNT    >  triggerConfig->Polarity       ) &&
        ( LPTIM_FILTER_CNT      >  triggerConfig->Filter         ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used    ) &&
        ( LPTIM_FUNCTION_ACTIVE != lpTim_State[periphId].Running )    )
    {
        if( LPTIM_FUNCTION_ACTIVE == triggerConfig->TriggerActive )
        {
            if( LPTIM_POLARITY_HIGH == triggerConfig->Polarity )
            {
                cfgrValue = LPTIM_CFGR_TRIGEN_0;
            }
            else
            {
                cfgrValue = LPTIM_CFGR_TRIGEN_1;
            }
        }
        else
        {
            cfgrValue = 0u;
        }

        cfgrValue |= ( (uint32_t)triggerConfig->Filter << LPTIM_CFGR_TRGFLT_Pos ) & LPTIM_CFGR_TRGFLT;

        lpTim_State[periphId].RegImage.Cfgr = ( lpTim_State[periphId].RegImage.Cfgr &
                                                ~( LPTIM_CFGR_TRIGEN | LPTIM_CFGR_TRGFLT ) ) | cfgrValue;
        retState = LpTim_Restore_Config( periphId );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Configures the digital filter of a channel input
 *
 * \note Only the instances with channels (STM32H7R / STM32H7S LPTIM1 .. LPTIM3) have the channel input
 *       filter (LPTIM_CCMR1.ICxF); the function returns an error for the others. The filter is
 *       written by the reset and restore of the instance: the call is rejected with an error while
 *       the instance is running.
 *
 * \param periphId  [in] : Instance of the channel.
 * \param channelId [in] : Channel whose input filter is configured.
 * \param filter    [in] : Requested filter length.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_InputFilter( lpTim_PeriphId_t periphId,
                                            lpTim_ChannelId_t channelId,
                                            lpTim_Filter_t filter )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

#if defined(STM32H7RS)
    if( ( LPTIM_PERIPH_CNT      >  periphId                          ) &&
        ( LPTIM_CHANNEL_CNT     >  channelId                         ) &&
        ( LPTIM_FILTER_CNT      >  filter                            ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used        ) &&
        ( LPTIM_FUNCTION_ACTIVE != lpTim_State[periphId].Running     ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_Features[periphId].Channels )    )
    {
        if( LPTIM_CHANNEL_1 == channelId )
        {
            lpTim_State[periphId].RegImage.Ccmr1 = ( lpTim_State[periphId].RegImage.Ccmr1 & ~LPTIM_CCMR1_IC1F ) |
                                                   ( (uint32_t)filter << LPTIM_CCMR1_IC1F_Pos );
        }
        else
        {
            lpTim_State[periphId].RegImage.Ccmr1 = ( lpTim_State[periphId].RegImage.Ccmr1 & ~LPTIM_CCMR1_IC2F ) |
                                                   ( (uint32_t)filter << LPTIM_CCMR1_IC2F_Pos );
        }

        retState = LpTim_Restore_Config( periphId );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }
#else
    ( void )periphId;
    ( void )channelId;
    ( void )filter;

    /* The older LPTIM has no channel input */
    retState = LPTIM_REQUEST_ERROR;
#endif /* STM32H7RS */

    return ( retState );
}

/* ------------------------- Encoder and pulse counter ---------------------------- */

/**
 * \brief Configures the encoder mode of an instance
 *
 * The active edge of the two inputs selects the encoder sub-mode (LPTIM_CFGR.CKPOL: rising edge =
 * sub-mode 1, falling edge = sub-mode 2), the filter is LPTIM_CFGR.CKFLT (RM0433 43.4.14, RM0477
 * 46.4.15). LPTIM_CFGR is written by the reset and restore of the instance: the call is rejected with
 * an error while the instance is running.
 *
 * \param periphId      [in] : Instance to configure (initialized in the encoder mode).
 * \param encoderConfig [in] : Encoder configuration.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_EncoderConfig( lpTim_PeriphId_t periphId,
                                              const lpTim_EncoderConfig_t * const encoderConfig )
{
    lpTim_RequestState_t retState  = LPTIM_REQUEST_ERROR;
    lpTim_RegValue_t     cfgrValue = 0u;

    if( ( LPTIM_NULL_PTR        != encoderConfig                 ) &&
        ( LPTIM_PERIPH_CNT      >  periphId                      ) &&
        ( LPTIM_POLARITY_CNT    >  encoderConfig->Polarity       ) &&
        ( LPTIM_FILTER_CNT      >  encoderConfig->InputFilter    ) &&
        ( LPTIM_MODE_ENCODER    == lpTim_State[periphId].Mode    ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used    ) &&
        ( LPTIM_FUNCTION_ACTIVE != lpTim_State[periphId].Running )    )
    {
        if( LPTIM_POLARITY_LOW == encoderConfig->Polarity )
        {
            cfgrValue = LPTIM_CFGR_CKPOL_0;
        }
        else
        {
            /* Rising edge, encoder sub-mode 1, CKPOL stays 0 */
            cfgrValue = 0u;
        }

        cfgrValue |= ( (uint32_t)encoderConfig->InputFilter << LPTIM_CFGR_CKFLT_Pos ) & LPTIM_CFGR_CKFLT;

        lpTim_State[periphId].RegImage.Cfgr = ( lpTim_State[periphId].RegImage.Cfgr &
                                                ~( LPTIM_CFGR_CKPOL | LPTIM_CFGR_CKFLT ) ) | cfgrValue;
        retState = LpTim_Restore_Config( periphId );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Reads the current direction of the encoder / pulse counter
 *
 * \param periphId  [in]  : Instance to query.
 * \param direction [out] : Current counting direction, updated by \ref LpTim_Task or by the
 *        LPTIM_EVENT_DIRECTION_UP / LPTIM_EVENT_DIRECTION_DOWN interrupt.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Get_EncoderDirection( lpTim_PeriphId_t periphId, lpTim_Direction_t * const direction )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_NULL_PTR        != direction                  ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        *direction = lpTim_State[periphId].Direction;
        retState   = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Reads the pulse count of an instance in the pulse counter mode
 *
 * \param periphId   [in]  : Instance to query.
 * \param pulseCount [out] : Current counter value.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Get_PulseCount( lpTim_PeriphId_t periphId, lpTim_Counter_t * const pulseCount )
{
    return ( LpTim_Get_Counter( periphId, pulseCount ) );
}

/* --------------------------- Interrupts and DMA --------------------------------- */

/**
 * \brief Configures the NVIC interrupt priority of an instance
 *
 * \param periphId [in] : Instance to configure.
 * \param irqPrio  [in] : Requested interrupt priority.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_IrqPriority( lpTim_PeriphId_t periphId, lpTim_IrqPrio_t irqPrio )
{
    lpTim_RequestState_t retState  = LPTIM_REQUEST_ERROR;
    nvic_RequestState_t  nvicState = NVIC_REQUEST_ERROR;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        nvicState = Nvic_Set_PeriphIrq_Prio( lpTim_PeriphIrq[periphId], irqPrio );
    }
    else
    {
        nvicState = NVIC_REQUEST_ERROR;
    }

    if( NVIC_REQUEST_OK == nvicState )
    {
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Enables an event of an instance (interrupt and / or polled flag)
 *
 * \note Older LPTIM of the classic lines: LPTIM_IER can be changed only with the instance disabled,
 *       the new value is written by the reset and restore of the instance - a running instance is
 *       rejected with an error. An event the instance does not have (channel events of an instance
 *       without channels, direction events without the encoder mode) returns an error.
 *
 * \param periphId [in] : Instance to configure.
 * \param eventId  [in] : Event to enable.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_IrqActive( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    const uint32_t       dierBit  = LpTim_Event_DierBit( periphId, eventId );

    if( ( LPTIM_EVENT_NO_BIT    != dierBit                    ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        retState = LpTim_Write_Dier( periphId, ( lpTim_State[periphId].RegImage.Dier | dierBit ) );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Disables an event of an instance
 *
 * \note Older LPTIM of the classic lines: as \ref LpTim_Set_IrqActive, a running instance is
 *       rejected with an error.
 *
 * \param periphId [in] : Instance to configure.
 * \param eventId  [in] : Event to disable.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_IrqInactive( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;
    const uint32_t       dierBit  = LpTim_Event_DierBit( periphId, eventId );

    if( ( LPTIM_EVENT_NO_BIT    != dierBit                    ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        retState = LpTim_Write_Dier( periphId, ( lpTim_State[periphId].RegImage.Dier & ~dierBit ) );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Registers the callback called from the interrupt of an event
 *
 * \param periphId [in] : Instance to configure.
 * \param eventId  [in] : Event whose callback is registered.
 * \param callback [in] : Callback to register, may be LPTIM_NULL_PTR to unregister.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_IrqCallback( lpTim_PeriphId_t periphId,
                                            lpTim_EventId_t eventId,
                                            lpTim_Callback_t callback )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

    if( ( LPTIM_PERIPH_CNT      >  periphId                   ) &&
        ( LPTIM_EVENT_CNT       >  eventId                    ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        lpTim_State[periphId].EventCbk[eventId] = callback;
        retState                                = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Enables the DMA request of an event of an instance
 *
 * \note Only the instances with channels of STM32H7R / STM32H7S (LPTIM1 .. LPTIM3) have DMA requests
 *       (update, capture 1, capture 2); the function returns an error for the others and for the older
 *       LPTIM of the classic lines.
 *
 * \param periphId [in] : Instance to configure.
 * \param eventId  [in] : Event whose DMA request is enabled (update or capture only).
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_DmaRequestActive( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

#if defined(STM32H7RS)
    uint32_t dmaBit = LPTIM_EVENT_NO_BIT;

    if( LPTIM_PERIPH_CNT > periphId )
    {
        dmaBit = LpTim_Event_DmaBit( periphId, eventId );
    }
    else
    {
        /* Invalid instance */
    }

    if( ( LPTIM_EVENT_NO_BIT    != dmaBit                     ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        retState = LpTim_Reg_Set_DierConfirmed( periphId, ( lpTim_State[periphId].RegImage.Dier | dmaBit ) );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }
#else
    ( void )periphId;
    ( void )eventId;

    /* The older LPTIM has no DMA request */
    retState = LPTIM_REQUEST_ERROR;
#endif /* STM32H7RS */

    return ( retState );
}


/**
 * \brief Disables the DMA request of an event of an instance
 *
 * \note As \ref LpTim_Set_DmaRequestActive: an error for the instances without DMA requests.
 *
 * \param periphId [in] : Instance to configure.
 * \param eventId  [in] : Event whose DMA request is disabled.
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_Set_DmaRequestInactive( lpTim_PeriphId_t periphId, lpTim_EventId_t eventId )
{
    lpTim_RequestState_t retState = LPTIM_REQUEST_ERROR;

#if defined(STM32H7RS)
    uint32_t dmaBit = LPTIM_EVENT_NO_BIT;

    if( LPTIM_PERIPH_CNT > periphId )
    {
        dmaBit = LpTim_Event_DmaBit( periphId, eventId );
    }
    else
    {
        /* Invalid instance */
    }

    if( ( LPTIM_EVENT_NO_BIT    != dmaBit                     ) &&
        ( LPTIM_FUNCTION_ACTIVE == lpTim_State[periphId].Used )    )
    {
        retState = LpTim_Reg_Set_DierConfirmed( periphId, ( lpTim_State[periphId].RegImage.Dier & ~dmaBit ) );
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }
#else
    ( void )periphId;
    ( void )eventId;

    /* The older LPTIM has no DMA request */
    retState = LPTIM_REQUEST_ERROR;
#endif /* STM32H7RS */

    return ( retState );
}

/* ---------------------------------- Pins ---------------------------------------- */

/**
 * \brief Configures the GPIO pin of a channel output (PWM / output compare)
 *
 * \param pinId [in] : Pin to configure (one of the device's lpTim_OutputPin_t items).
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_InitOutputGpio( lpTim_OutputPin_t pinId )
{
    lpTim_RequestState_t retState      = LPTIM_REQUEST_ERROR;
    gpio_RequestState_t  gpioInitState = GPIO_REQUEST_ERROR;
    gpio_Config_t        pinConfig     = { 0u };

    pinConfig.PortId         = (gpio_PortId_t)LPTIM_BIT_MASK_DECODE_PORT( pinId );
    pinConfig.PinId          = (gpio_PinId_t)LPTIM_BIT_MASK_DECODE_PIN( pinId );
    pinConfig.PinMode        = GPIO_PIN_MODE_ALTERNATE;
    pinConfig.PinPull        = GPIO_PIN_PULL_NONE;
    pinConfig.PinSpeed       = GPIO_PIN_SPEED_MEDIUM;
    pinConfig.PinOutType     = GPIO_PIN_OUTPUT_PUSHPULL;
    pinConfig.PinAltFunction = (gpio_AltFunction_t)LPTIM_BIT_MASK_DECODE_AF( pinId );

    gpioInitState = Gpio_Init( &pinConfig );

    if( GPIO_REQUEST_ERROR != gpioInitState )
    {
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Configures the GPIO pin of a channel input (input capture / encoder / pulse counter)
 *
 * \param pinId [in] : Pin to configure (one of the device's lpTim_InputPin_t items).
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_InitInputGpio( lpTim_InputPin_t pinId )
{
    lpTim_RequestState_t retState      = LPTIM_REQUEST_ERROR;
    gpio_RequestState_t  gpioInitState = GPIO_REQUEST_ERROR;
    gpio_Config_t        pinConfig     = { 0u };

    pinConfig.PortId         = (gpio_PortId_t)LPTIM_BIT_MASK_DECODE_PORT( pinId );
    pinConfig.PinId          = (gpio_PinId_t)LPTIM_BIT_MASK_DECODE_PIN( pinId );
    pinConfig.PinMode        = GPIO_PIN_MODE_ALTERNATE;
    pinConfig.PinPull        = GPIO_PIN_PULL_NONE;
    pinConfig.PinSpeed       = GPIO_PIN_SPEED_MEDIUM;
    pinConfig.PinOutType     = GPIO_PIN_OUTPUT_PUSHPULL;
    pinConfig.PinAltFunction = (gpio_AltFunction_t)LPTIM_BIT_MASK_DECODE_AF( pinId );

    gpioInitState = Gpio_Init( &pinConfig );

    if( GPIO_REQUEST_ERROR != gpioInitState )
    {
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Configures the GPIO pin of the external trigger input
 *
 * \param pinId [in] : Pin to configure (one of the device's lpTim_TriggerPin_t items).
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_InitTriggerGpio( lpTim_TriggerPin_t pinId )
{
    lpTim_RequestState_t retState      = LPTIM_REQUEST_ERROR;
    gpio_RequestState_t  gpioInitState = GPIO_REQUEST_ERROR;
    gpio_Config_t        pinConfig     = { 0u };

    pinConfig.PortId         = (gpio_PortId_t)LPTIM_BIT_MASK_DECODE_PORT( pinId );
    pinConfig.PinId          = (gpio_PinId_t)LPTIM_BIT_MASK_DECODE_PIN( pinId );
    pinConfig.PinMode        = GPIO_PIN_MODE_ALTERNATE;
    pinConfig.PinPull        = GPIO_PIN_PULL_NONE;
    pinConfig.PinSpeed       = GPIO_PIN_SPEED_MEDIUM;
    pinConfig.PinOutType     = GPIO_PIN_OUTPUT_PUSHPULL;
    pinConfig.PinAltFunction = (gpio_AltFunction_t)LPTIM_BIT_MASK_DECODE_AF( pinId );

    gpioInitState = Gpio_Init( &pinConfig );

    if( GPIO_REQUEST_ERROR != gpioInitState )
    {
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}


/**
 * \brief Configures the GPIO pin of the external clock input
 *
 * \param pinId [in] : Pin to configure (one of the device's lpTim_ExtClkPin_t items).
 *
 * \return State of request execution. Returns "OK" if request was success,
 *         otherwise return error.
 */
lpTim_RequestState_t LpTim_InitExtClkGpio( lpTim_ExtClkPin_t pinId )
{
    lpTim_RequestState_t retState      = LPTIM_REQUEST_ERROR;
    gpio_RequestState_t  gpioInitState = GPIO_REQUEST_ERROR;
    gpio_Config_t        pinConfig     = { 0u };

    pinConfig.PortId         = (gpio_PortId_t)LPTIM_BIT_MASK_DECODE_PORT( pinId );
    pinConfig.PinId          = (gpio_PinId_t)LPTIM_BIT_MASK_DECODE_PIN( pinId );
    pinConfig.PinMode        = GPIO_PIN_MODE_ALTERNATE;
    pinConfig.PinPull        = GPIO_PIN_PULL_NONE;
    pinConfig.PinSpeed       = GPIO_PIN_SPEED_MEDIUM;
    pinConfig.PinOutType     = GPIO_PIN_OUTPUT_PUSHPULL;
    pinConfig.PinAltFunction = (gpio_AltFunction_t)LPTIM_BIT_MASK_DECODE_AF( pinId );

    gpioInitState = Gpio_Init( &pinConfig );

    if( GPIO_REQUEST_ERROR != gpioInitState )
    {
        retState = LPTIM_REQUEST_OK;
    }
    else
    {
        retState = LPTIM_REQUEST_ERROR;
    }

    return ( retState );
}

/**
 * \author Mr.Nobody
 * \file LpTim.h
 * \ingroup LpTim
 * \brief LpTim module private header file
 *
 * This file contains the functionality private to the module (not shared
 * with the application or other modules through the Port file).
 *
 */

#ifndef LPTIM_LPTIM_H
#define LPTIM_LPTIM_H

#ifdef __cplusplus
extern "C" {
#endif

/* ============================= INCLUDES =================================== */
#include "LpTim_Port.h"                     /* Module public interface        */
#include "LpTim_Reg.h"                      /* Module register component      */
#include "Rcc_Port.h"                       /* Rcc Port module definitions    */
/* ============================= TYPEDEFS =================================== */

/** \brief Raw value of an LPTIM register (bit fields of the CMSIS header) */
typedef uint32_t lpTim_RegValue_t;


/**
 * \brief Register values of an instance kept by the module
 *
 * The instance is disabled only by the reset of the RCC (device erratum "Device may remain stuck in
 * LPTIM interrupt when entering Stop mode", the ENABLE bit is never cleared), which clears every
 * register: the module writes these values again after each reset. LPTIM_CFGR (and LPTIM_IER of the
 * older LPTIM) can be written only with the instance disabled, so a change of them is applied by a
 * reset and a restore of the instance (\ref LpTim_Init, a stopped instance only).
 */
typedef struct
{
    lpTim_RegValue_t   Cfgr;  /**< LPTIM_CFGR                                */
    lpTim_RegValue_t   Dier;  /**< LPTIM_DIER (LPTIM_IER of the older LPTIM) */
    lpTim_Counter_t    Arr;   /**< LPTIM_ARR                                 */
    lpTim_Counter_t    Ccr1;  /**< LPTIM_CCR1 (LPTIM_CMP of the older LPTIM) */
#if defined(STM32H7RS)
    lpTim_RegValue_t   Ccmr1; /**< LPTIM_CCMR1 (instances with channels)     */
    lpTim_Counter_t    Ccr2;  /**< LPTIM_CCR2 (instances with channels)      */
    lpTim_Repetition_t Rcr;   /**< LPTIM_RCR                                 */
#endif /* STM32H7RS */
}   lpTim_RegImage_t;


/** \brief Run-time state kept by the module for a single LPTIM instance */
typedef struct
{
    lpTim_FunctionState_t Used;                           /**< LPTIM_FUNCTION_ACTIVE once \ref LpTim_Init succeeded  */
    lpTim_FunctionState_t Running;                        /**< LPTIM_FUNCTION_ACTIVE while the instance is running   */
    lpTim_Mode_t          Mode;                           /**< Configured operating mode                             */
    lpTim_StartMode_t     StartMode;                      /**< Configured start mode                                 */
    lpTim_ClkSource_t     ClkSrc;                         /**< Configured clock source                               */
    lpTim_FunctionState_t WakeupCapable;                  /**< LPTIM_FUNCTION_ACTIVE if ClkSrc runs in Stop mode     */
    lpTim_Period_us_t     Period;                         /**< Last requested period in us                           */
    lpTim_Frequency_Hz_t  ClkFreqHz;                      /**< Kernel clock frequency of the configured clock source */
    lpTim_Direction_t     Direction;                      /**< Last direction reported by \ref LpTim_Task            */
    lpTim_Callback_t      EventCbk[LPTIM_EVENT_CNT];      /**< Callback of every event (UPDATE included)             */
    lpTim_ChannelMode_t   ChannelMode[LPTIM_CHANNEL_CNT]; /**< Configured mode of every channel                      */
    lpTim_RegImage_t      RegImage;                       /**< Register values restored after the RCC reset          */
}   lpTim_State_t;


/** \brief Kernel clock source of an instance: Rcc identification, instance and Stop mode capability */
typedef struct
{
    rcc_PeriphId_t        RccId;    /**< Rcc peripheral identification of the source           */
    lpTim_PeriphId_t      PeriphId; /**< Instance the source belongs to                        */
    lpTim_FunctionState_t Wakeup;   /**< LPTIM_FUNCTION_ACTIVE if the source runs in Stop mode */
}   lpTim_ClkSrcInfo_t;


/** \brief Hardware features of an instance (STM32H7 implementation tables of the reference manuals) */
typedef struct
{
    lpTim_FunctionState_t Channels; /**< ACTIVE: two capture/compare channels, INACTIVE: the single output */
    lpTim_FunctionState_t Encoder;  /**< ACTIVE: encoder mode (input 2 available)                          */
}   lpTim_Features_t;

/* ========================= SYMBOLIC CONSTANTS ============================= */

/** Bound of the wait loop on a register write confirmation flag */
#define LPTIM_REG_WAIT_LIMIT                 ( 10000u )

/** Width, in bits, of the 16-bit counter / auto-reload / compare registers */
#define LPTIM_COUNTER_BIT_WIDTH              ( 16u )

/** Smallest prescaler divider value (CFGR.PRESC = 0) */
#define LPTIM_PRESCALER_MIN                  ( 1u )

/** Largest prescaler divider value (CFGR.PRESC = 7) */
#define LPTIM_PRESCALER_MAX                  ( 128u )

/** Number of microseconds in one second, used for the period / frequency conversion */
#define LPTIM_US_PER_SECOND                  ( 1000000u )

/** Permille base used for the PWM duty cycle conversion */
#define LPTIM_DUTY_PERMILLE_MAX              ( 1000u )

/* ========================= EXPORTED MACROS ================================ */
/* ========================= EXPORTED VARIABLES ============================= */
/* ======================== EXPORTED FUNCTIONS ============================== */

#ifdef __cplusplus
}
#endif

#endif /* LPTIM_LPTIM_H */

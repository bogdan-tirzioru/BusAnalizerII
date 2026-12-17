/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32h7xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
#define LED1_Pin GPIO_PIN_3
#define LED1_GPIO_Port GPIOE
#define LED0_Pin GPIO_PIN_4
#define LED0_GPIO_Port GPIOE
#define FD2_STBM_Pin GPIO_PIN_8
#define FD2_STBM_GPIO_Port GPIOF
#define USB_PH_RESET_Pin GPIO_PIN_8
#define USB_PH_RESET_GPIO_Port GPIOD
#define USB_EN_OSC_Pin GPIO_PIN_9
#define USB_EN_OSC_GPIO_Port GPIOD
#define FD1_STBM_Pin GPIO_PIN_3
#define FD1_STBM_GPIO_Port GPIOD

/* USER CODE BEGIN Private defines */

/*
 * Feature switches. 1 = block is initialised and run, 0 = skipped.
 * Clock, GPIO, DMA and USART1 (console) are always on.
 * Rev B bring-up: HyperRAM on (IC3 fitted on board #1, 2026-12-17), CAN on
 * (J4 only, 2026-12-17), the rest off. The 1 s stats line in the main loop is the heartbeat (counters stay 0).
 * Each can be overridden from the compiler command line, e.g. -DBA2_ENABLE_CAN=1.
 * HyperRAM capture runs only when both CAN and HYPERRAM are 1.
 */
#ifndef BA2_ENABLE_CAN
#define BA2_ENABLE_CAN       1  /* CAN sniffer (channels below)          */
#endif
/*
 * CAN channels, used only when BA2_ENABLE_CAN is 1.
 * CAN2 = FDCAN3, PF6/PF7, U2 TJA1044, J4 (non-isolated), STB on PF8.
 * CAN1 = FDCAN1, J5, IC4 ADM3055E (isolated). Keep it 0 for now: the
 * generated code still puts FDCAN1 on PA11/PA12 (USB FS D-/D+) and
 * FD1_STBM on PA10; Rev B uses PD0/PD1 and PD3 (docs/PIN_AUDIT.md F1/F2).
 */
#ifndef BA2_ENABLE_CAN_ISO
#define BA2_ENABLE_CAN_ISO   0  /* CAN1, FDCAN1, isolated, J5            */
#endif
/*
 * Bit rates, matched to the BA1 generator_CAN default (CAN FD + BRS,
 * 1 Mbit/s nominal, 5 Mbit/s data, 80 MHz FDCAN clock, same time quanta).
 * Nominal: 500000 or 1000000. Data: 2000000 or 5000000.
 * The controller runs in FD+BRS format, so it also receives classic
 * frames at the nominal rate (generator "can classic 1m" / "500k").
 */
#ifndef BA2_CAN_NOMINAL_BITRATE
#define BA2_CAN_NOMINAL_BITRATE  1000000U
#endif
#ifndef BA2_CAN_DATA_BITRATE
#define BA2_CAN_DATA_BITRATE     5000000U
#endif
#ifndef BA2_ENABLE_SD
#define BA2_ENABLE_SD        0  /* SDMMC1, FatFs and their tests         */
#endif
#ifndef BA2_ENABLE_HYPERRAM
#define BA2_ENABLE_HYPERRAM  1  /* OCTOSPI1 HyperRAM and its tests       */
#endif
#ifndef BA2_ENABLE_RTC
#define BA2_ENABLE_RTC       0  /* RTC init and RTC test                 */
#endif
#ifndef BA2_CLOCK_FROM_HSI
#define BA2_CLOCK_FROM_HSI   0  /* 1: PLL1 from HSI instead of HSE (Q3)  */
#endif
#ifndef BA2_ENABLE_LSE
#define BA2_ENABLE_LSE       1  /* 0: do not start the 32 kHz crystal Q2  */
#endif
#ifndef BA2_LSE_DRIVE
/* Q2 drive: RCC_LSEDRIVE_LOW / _MEDIUMLOW / _MEDIUMHIGH / _HIGH.
 * HIGH because Q2 only started when touched with LOW (board #1, 2026-12-17). */
#define BA2_LSE_DRIVE        RCC_LSEDRIVE_HIGH
#endif
#ifndef BA2_ENABLE_USB
#define BA2_ENABLE_USB       0  /* USB HS device (USB3300 ULPI PHY)      */
#endif

/*
 * Protocol v0.1 self-test is kept in the project for regression testing,
 * but is intentionally disabled during normal boot.
 *
 * To enable it temporarily, define:
 *   BAII_PROTOCOL_SELFTEST_ON_BOOT
 */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */

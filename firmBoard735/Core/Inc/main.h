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
#define FD1_STBM_Pin GPIO_PIN_10
#define FD1_STBM_GPIO_Port GPIOA
#define USB_PHY_RESET_Pin GPIO_PIN_7
#define USB_PHY_RESET_GPIO_Port GPIOC

/* USER CODE BEGIN Private defines */

/*
 * Rev B bring-up switch.
 *   1: main() runs only Core/Src/bringup.c (HSI 64 MHz, USART1 PB14/PB15
 *      at 115200 8N1, LEDs PE4/PE3). Nothing else is initialised.
 *   0: normal firmware.
 * Can also be set from the compiler command line (-DBA2_BRINGUP_MINIMAL=0).
 */
#ifndef BA2_BRINGUP_MINIMAL
#define BA2_BRINGUP_MINIMAL 1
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

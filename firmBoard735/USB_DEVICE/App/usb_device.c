/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : usb_device.c
  * @version        : v1.0_Cube
  * @brief          : This file implements the USB Device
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

/* Includes ------------------------------------------------------------------*/

#include "usb_device.h"
#include "usbd_core.h"
#include "usbd_desc.h"
#include "usbd_cdc.h"
#include "usbd_cdc_if.h"

/* USER CODE BEGIN Includes */
#include "main.h"
#if BA2_USB_CLASS == BA2_USB_CLASS_GS_USB
#include "usbd_gs_desc.h"
#include "usbd_gs_usb.h"
#endif
#include <stdio.h>
#include "console.h"
/* USER CODE END Includes */

/* USER CODE BEGIN PV */
/* Private variables ---------------------------------------------------------*/

/* USER CODE END PV */

/* USER CODE BEGIN PFP */
/* Private function prototypes -----------------------------------------------*/

/* USER CODE END PFP */

/* USB Device Core handle declaration. */
USBD_HandleTypeDef hUsbDeviceHS;

/*
 * -- Insert your variables declaration here --
 */
/* USER CODE BEGIN 0 */
extern UART_HandleTypeDef huart1;
extern PCD_HandleTypeDef hpcd_USB_OTG_HS;
/* USER CODE END 0 */

/*
 * -- Insert your external function declaration here --
 */
/* USER CODE BEGIN 1 */
/*
 * External Waveshare USB3300: RESET is active HIGH, not NRST polarity.
 * PD8 (USB_PH_RESET) is asserted by MX_GPIO_Init(). Keep STP high while the PHY starts;
 * HAL_PCD_MspInit() hands STP back to the ULPI alternate function later.
 *
 * USB3300 datasheet sections 6.1.9.2/3 and 6.1.11 require an active CLKOUT
 * before RESET release, and stable PHY inputs for two clocks afterwards.
 * The 10 ms guard allows startup/wake-up with valid power and a working
 * module crystal. Verify the 60 MHz clock on hardware; this is not a
 * clock/power detector and does not restore the ULPI registers to POR.
 */
static void USB_ExternalPhyReset(void)
{
  GPIO_InitTypeDef gpio = {0};

  HAL_GPIO_WritePin(USB_PH_RESET_GPIO_Port, USB_PH_RESET_Pin, GPIO_PIN_SET);
  HAL_GPIO_WritePin(GPIOC, GPIO_PIN_0, GPIO_PIN_SET);
  gpio.Pin = GPIO_PIN_0; /* ULPI STP: startup protection / wake request */
  gpio.Mode = GPIO_MODE_OUTPUT_PP;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOC, &gpio);

  Console_Printf("USB PHY: PD8 RESET asserted, STP high; startup guard 10 ms\r\n");
  HAL_Delay(10U);
  HAL_GPIO_WritePin(USB_PH_RESET_GPIO_Port, USB_PH_RESET_Pin, GPIO_PIN_RESET);
  HAL_Delay(1U); /* Keep STP and data inputs stable after RESET release. */
  Console_Printf("USB PHY: PD8 RESET released low; recovery guard 1 ms complete\r\n");
}

/*
 * Bring-up check: is the USB3300 60 MHz CLKOUT reaching PA5 (ULPI_CK)?
 * PA5 is read as a plain input before HAL_PCD_MspInit() switches it to AF10.
 * Reads are far slower than 60 MHz, so a running clock gives a random mix of
 * 0 and 1; a missing clock gives all 0 or all 1. Without this clock the OTG
 * core soft reset never finishes and HAL_PCD_Init() fails.
 */
static void USB_CheckUlpiClock(void)
{
  GPIO_InitTypeDef gpio = {0};
  uint32_t ones = 0U;
  const uint32_t samples = 4096U;

  __HAL_RCC_GPIOA_CLK_ENABLE();
  gpio.Pin = GPIO_PIN_5;
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &gpio);
  for (uint32_t i = 0U; i < samples; i++)
  {
    ones += (GPIOA->IDR >> 5) & 1U;
  }
  Console_Printf("USB PHY: ULPI_CK (PA5) %s, %lu of %lu samples high\r\n",
                 (ones == 0U || ones == samples) ? "STUCK - no 60 MHz clock from USB3300"
                                                 : "toggling",
                 (unsigned long)ones, (unsigned long)samples);
}

/* Keep the current attach sequence until its role in enumeration is verified. */
static void USB_DiagReconnect(void)
{
  if (HAL_PCD_DevDisconnect(&hpcd_USB_OTG_HS) != HAL_OK)
  {
    Console_Printf("USB: disconnect failed\r\n");
    return;
  }
  HAL_Delay(100U);
  if (HAL_PCD_DevConnect(&hpcd_USB_OTG_HS) != HAL_OK)
  {
    Console_Printf("USB: reconnect failed\r\n");
  }
}

/* Steps after USBD_Start(), shared by the CDC and gs_usb paths. */
static void USB_FinishInit(void)
{
  HAL_PWREx_EnableUSBVoltageDetector();
  HAL_Delay(100U); /* Preserve pre-reconnect timing pending A/B tests. */
  USB_DiagReconnect();
  Console_Printf("USB: HS/ULPI initialization complete\r\n");
}

#if BA2_USB_CLASS == BA2_USB_CLASS_GS_USB
/*
 * gs_usb (SocketCAN) class instead of the CubeMX CDC class. Called from
 * USB_DEVICE_Init_PreTreatment, which then returns, so the generated CDC
 * registration below never runs and CubeMX regeneration keeps this.
 */
static void USB_StartGsUsb(void)
{
  GS_USB_Desc_Init();
  if (USBD_Init(&hUsbDeviceHS, &GS_USB_Desc, DEVICE_HS) != USBD_OK)
  {
    Error_Handler();
  }
  if (USBD_RegisterClass(&hUsbDeviceHS, &USBD_GS_USB) != USBD_OK)
  {
    Error_Handler();
  }
  if (USBD_Start(&hUsbDeviceHS) != USBD_OK)
  {
    Error_Handler();
  }
  Console_Printf("USB: class gs_usb (SocketCAN), 1209:2323\r\n");
  USB_FinishInit();
}
#endif

/* Report USB device state changes on the console (call about once a second). */
void USB_Device_ReportState(void)
{
  static uint8_t last_state = 0xFFU;
  uint8_t state = hUsbDeviceHS.dev_state;

  if (state == last_state)
  {
    return;
  }
  last_state = state;

  const char *name = "unknown";
  switch (state)
  {
    case USBD_STATE_DEFAULT:    name = "default (no host reset yet)"; break;
    case USBD_STATE_ADDRESSED:  name = "addressed"; break;
    case USBD_STATE_CONFIGURED: name = "configured"; break;
    case USBD_STATE_SUSPENDED:  name = "suspended"; break;
    default: break;
  }
  Console_Printf("USB state: %s, speed=%s\r\n", name,
                 (hUsbDeviceHS.dev_speed == USBD_SPEED_HIGH) ? "HS" :
                 (hUsbDeviceHS.dev_speed == USBD_SPEED_FULL) ? "FS" : "other");
}

/* USER CODE END 1 */

/**
  * Init USB device Library, add supported class and start the library
  * @retval None
  */
void MX_USB_DEVICE_Init(void)
{
  /* USER CODE BEGIN USB_DEVICE_Init_PreTreatment */
#if !BA2_ENABLE_USB
  return; /* feature switch off (main.h) */
#endif
  /*
   * USB bring-up diagnostics need Console_Printf() before the USB stack starts.
   * USART1 and its DMA are already initialized by main() at this point.
   */
  Console_Init(&huart1);
  Console_Printf("USB: starting HS/ULPI initialization\r\n");

  /*
   * STM32H735 PC2_C and PC3_C reach the digital PC2/PC3 functions through
   * internal analog switches. ULPI DIR and NXT use these two _C pads on this
   * package, so explicitly close both switches for deterministic bring-up.
   * CLOSE is encoded as 0 in the H7 HAL. This is harmless if the package
   * reset state already has the switches closed.
   */
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  HAL_SYSCFG_AnalogSwitchConfig(SYSCFG_SWITCH_PC2, SYSCFG_SWITCH_PC2_CLOSE);
  HAL_SYSCFG_AnalogSwitchConfig(SYSCFG_SWITCH_PC3, SYSCFG_SWITCH_PC3_CLOSE);
  Console_Printf("USB: PC2_C/PC3_C analog switches forced closed, PMCR=0x%08lX\r\n",
         (unsigned long)SYSCFG->PMCR);

  USB_ExternalPhyReset();
  USB_CheckUlpiClock();

#if BA2_USB_CLASS == BA2_USB_CLASS_GS_USB
  USB_StartGsUsb();
  return; /* skip the generated CDC class registration */
#endif

  /* USER CODE END USB_DEVICE_Init_PreTreatment */

  /* Init Device Library, add supported class and start the library. */
  if (USBD_Init(&hUsbDeviceHS, &HS_Desc, DEVICE_HS) != USBD_OK)
  {
    Error_Handler();
  }
  if (USBD_RegisterClass(&hUsbDeviceHS, &USBD_CDC) != USBD_OK)
  {
    Error_Handler();
  }
  if (USBD_CDC_RegisterInterface(&hUsbDeviceHS, &USBD_Interface_fops_HS) != USBD_OK)
  {
    Error_Handler();
  }
  if (USBD_Start(&hUsbDeviceHS) != USBD_OK)
  {
    Error_Handler();
  }

  /* USER CODE BEGIN USB_DEVICE_Init_PostTreatment */
  USB_FinishInit();

  /* USER CODE END USB_DEVICE_Init_PostTreatment */
}

/**
  * @}
  */

/**
  * @}
  */


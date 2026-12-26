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

/* Optional switch overrides for one build, written by the Jenkins job
 * (FIRMWARE_DEFINES) or by hand. The file is not in git. */
#if __has_include("ba2_build_config.h")
#include "ba2_build_config.h"
#endif

/*
 * What BA2 does at an error that it can't carry on with (docs/HEALTH.md):
 * 0 = development build: it stops, says why on the console and answers there.
 * 1 = production build: it restarts, with a watchdog for a hanging program.
 * Both write every error to the error log. Restart by command works in both.
 */
#ifndef BA2_PRODUCTION
#define BA2_PRODUCTION       0
#endif

/* Firmware version for the PC and the console. Raise it with every change that
 * users notice. The commit is filled in by hil/write_build_config.sh. */
#ifndef BA2_VERSION
#define BA2_VERSION          "0.3.0"
#endif
#ifndef BA2_GIT_COMMIT
#define BA2_GIT_COMMIT       "unknown"
#endif
#ifndef BA2_GIT_MODIFIED
#define BA2_GIT_MODIFIED     0  /* 1 = built from files that are not in git */
#endif

/*
 * Feature switches. 1 = block is initialised and run, 0 = skipped.
 * Clock, GPIO, DMA and USART1 (console) are always on.
 * Each MX_xxx_Init() returns early from its USER CODE 0 block when its
 * switch is 0, so the switches survive CubeMX regeneration.
 * Rev B bring-up: HyperRAM on (IC3 fitted on board #1, 2026-12-17), CAN on
 * (J4 2026-12-17, J5 isolated added 2026-12-20), the rest off. The 1 s stats line in the main loop is the heartbeat (counters stay 0).
 * Each can be overridden from the compiler command line, e.g. -DBA2_ENABLE_CAN=1.
 * HyperRAM capture runs only when both CAN and HYPERRAM are 1.
 */
#ifndef BA2_ENABLE_CAN
#define BA2_ENABLE_CAN       1  /* CAN sniffer (channels below)          */
#endif
/*
 * CAN channels, used only when BA2_ENABLE_CAN is 1.
 * CAN2 = FDCAN3, PF6/PF7, U2 TJA1044, J4 (non-isolated), STB on PF8.
 * CAN1 = FDCAN1, PD0/PD1, J5, IC4 ADM3055E (isolated), STBY on PD3.
 * PD3 starts high (standby); MX_FDCAN1_Init() drives it low when enabled.
 */
#ifndef BA2_ENABLE_CAN_ISO
#define BA2_ENABLE_CAN_ISO   1  /* CAN1, FDCAN1, isolated, J5            */
#endif
/*
 * Bit rates, matched to the BA1 generator_CAN (CAN FD + BRS, 80 MHz FDCAN
 * clock, same time quanta). Default 1 Mbit/s nominal, 5 Mbit/s data: set the
 * generator with "can fd 1m 5m". Nominal: 500000 or 1000000.
 * Data: 2000000 or 5000000. 5 Mbit/s lost 0.1-0.3 % of frames on
 * Rev B #1 while the HyperRAM was in use, see docs/HW_ISSUES.md HW-016.
 * The controller runs in FD+BRS format, so it also receives classic
 * frames at the nominal rate (generator "can classic 1m" / "500k").
 */
#ifndef BA2_CAN_NOMINAL_BITRATE
#define BA2_CAN_NOMINAL_BITRATE  1000000U
#endif
#ifndef BA2_CAN_DATA_BITRATE
#define BA2_CAN_DATA_BITRATE     5000000U
#endif
/*
 * 5 Mbit/s data-phase sample point: time segment 1 in tq of a 16 tq bit.
 * 12 = 81.25 % (generator), 11 = 75 %, 10 = 68.75 %. Earlier sampling
 * tolerates more ringing on the receive side (2026-12-21 J4/J5 FD losses).
 */
#ifndef BA2_CAN_DATA_5M_SEG1
#define BA2_CAN_DATA_5M_SEG1     12U
#endif
#ifndef BA2_ENABLE_SD
#define BA2_ENABLE_SD        0  /* SDMMC1, FatFs and their tests         */
#endif
#ifndef BA2_ENABLE_HYPERRAM
#define BA2_ENABLE_HYPERRAM  1  /* OCTOSPI1 HyperRAM and its tests       */
#endif
/* IC3 S70KL1282: 128 Mbit, two 8 MiB dies. Matches OCTOSPI1 DeviceSize 24;
 * ChipSelectBoundary 23 splits bursts at the die boundary. */
#define BA2_HYPERRAM_SIZE_BYTES  (16U * 1024U * 1024U)
/* Passes of the full 16 MiB pattern test at boot, 0 = off. It delays the
 * start of CAN and USB streaming, so it is off in normal firmware. */
#ifndef BA2_HYPERRAM_FULL_TEST
#define BA2_HYPERRAM_FULL_TEST   0
#endif
#ifndef BA2_ENABLE_RTC
#define BA2_ENABLE_RTC       0  /* RTC init and RTC test                 */
#endif
/* Clock source and LSE drive are set in CubeMX (HSE 8 MHz Q3, LSE Q2 with
 * drive High: Q2 only started when touched with Low, board #1 2026-12-17). */
#ifndef BA2_ENABLE_USB
#define BA2_ENABLE_USB       1  /* USB HS device (USB3300 ULPI PHY)      */
#endif
/*
 * USB device class, used only when BA2_ENABLE_USB is 1.
 * GS_USB: gs_usb / candleLight compatible, Linux mainline driver, SocketCAN
 *         (can0 = J4, can1 = J5). The host sets the bit rates ("ip link
 *         set canX type can ... listen-only on") and starts each channel;
 *         BA2_CAN_*_BITRATE above are then unused. Sending: see
 *         BA2_ENABLE_CAN_TX below.
 *         The HyperRAM then holds the buffers of can_buffers.h.
 * CDC:    the CubeMX-generated CDC echo (2026-12-21 bring-up); CAN starts at
 *         boot with the bit rates above and is captured to HyperRAM.
 */
#define BA2_USB_CLASS_CDC     0
#define BA2_USB_CLASS_GS_USB  1
#ifndef BA2_USB_CLASS
#define BA2_USB_CLASS        BA2_USB_CLASS_GS_USB
#endif
/* 1 when the USB host (gs_usb) owns CAN bit timing and start/stop. */
#define BA2_CAN_HOST_CONTROLLED \
    (BA2_ENABLE_CAN && BA2_ENABLE_USB && (BA2_USB_CLASS == BA2_USB_CLASS_GS_USB))

/*
 * Sending from the PC on J4 and J5, see can_tx.h. Only in the gs_usb build.
 * 1: a channel that the PC opens without "listen-only on" acknowledges frames
 *    and can send. With "listen-only on" it stays as silent as before.
 * 0: BA2 can never send. A channel opened without listen-only does not start,
 *    but Linux gets no error and shows it as up.
 * Passed on Rev B #1 on 2026-12-25 (hil profile can_tx); on by default since then.
 */
#ifndef BA2_ENABLE_CAN_TX
#define BA2_ENABLE_CAN_TX        1
#endif
#define BA2_CAN_TX \
    (BA2_CAN_HOST_CONTROLLED && BA2_ENABLE_CAN_TX)

/* 0 = leave out the playback of recorded frames (can_play.h), which needs the
 * HyperRAM and 50 KB of the DTCM. */
#ifndef BA2_ENABLE_PLAYBACK
#define BA2_ENABLE_PLAYBACK      1
#endif
#define BA2_CAN_PLAYBACK \
    (BA2_CAN_TX && BA2_HYPERRAM_BUFFERS && BA2_ENABLE_PLAYBACK)

/* HyperRAM as USB buffer, trigger recording and SD card buffer, see
 * can_buffers.h. Only in the gs_usb build. */
#ifndef BA2_HYPERRAM_BUFFERS
#define BA2_HYPERRAM_BUFFERS \
    (BA2_CAN_HOST_CONTROLLED && BA2_ENABLE_HYPERRAM)
#endif
/* Trigger after power-up: 1 = bus errors, 0 = off, 2 = record without ever
 * triggering (test: HyperRAM writes all the time). */
#ifndef BA2_TRIGGER_AT_BOOT
#define BA2_TRIGGER_AT_BOOT      1
#endif
/*
 * Slew rate of the HyperRAM pins, 0 (slow) to 3 (fastest, CubeMX setting).
 * Fast edges disturb CAN reception on Rev B #1 (HW-016): only 0 lost no
 * frames at 1M/5M. The clock is slower with it, because the MCU's slow pins
 * are only specified up to 12 to 16 MHz (DS13312 table 57).
 */
#ifndef BA2_HYPERRAM_PIN_SPEED
#define BA2_HYPERRAM_PIN_SPEED   0
#endif
/* Output drivers of the HyperRAM chip, CR0 bits 14:12: 1 = 115 ohm (weakest),
 * 2 = 67, 3 = 46, 0 = chip default, 34 ohm. Reading with the default disturbs
 * CAN (HW-016). Needs BA2_HYPERRAM_DQS_DELAY; run BA2_HYPERRAM_FULL_TEST after
 * a change. */
#ifndef BA2_HYPERRAM_DRIVE
#define BA2_HYPERRAM_DRIVE       1
#endif
/* Delay of the HyperRAM's data strobe RWDS in steps of about 5.5 ns, 0 = none.
 * It must land near the middle of a data bit: 38 ns at divider 20 (3 steps),
 * 21 ns at divider 11 (2 steps). */
#ifndef BA2_HYPERRAM_DQS_DELAY
#define BA2_HYPERRAM_DQS_DELAY   3
#endif
/* HyperRAM clock = 264 MHz / this. 20 = 13.2 MHz, 11 = 24 MHz (CubeMX). */
#ifndef BA2_HYPERRAM_CLOCK_DIVIDER
#define BA2_HYPERRAM_CLOCK_DIVIDER 20
#endif
/* 1 = log to the SD card while a PC uses the channels too. */
#ifndef BA2_SD_LOG_WITH_USB
#define BA2_SD_LOG_WITH_USB      0
#endif
/* Test only: read the HyperRAM all the time, to see whether that disturbs CAN
 * reception. */
#ifndef BA2_TEST_HYPERRAM_READS
#define BA2_TEST_HYPERRAM_READS  0
#endif
/* Test only: stop sending to USB for this long in every 10 s, as if the PC
 * were busy. 0 = off. */
#ifndef BA2_TEST_USB_STALL_MS
#define BA2_TEST_USB_STALL_MS    0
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

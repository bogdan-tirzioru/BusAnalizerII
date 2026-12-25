pipeline {
  agent any

  options {
    timestamps()
    disableConcurrentBuilds()
    buildDiscarder(logRotator(numToKeepStr: '20'))
    skipDefaultCheckout(true)
  }

  parameters {
    string(name: 'GIT_REF', defaultValue: '*/master',
           description: 'Git branch pattern or refs/tags/<tag>')
    booleanParam(name: 'RUN_HIL', defaultValue: false,
           description: 'After the build, flash the board with J-Link, capture its console and check it (hil/README.md)')
    text(name: 'FIRMWARE_DEFINES', defaultValue: '',
           description: 'Firmware switches for this build only, one NAME=VALUE per line, e.g. BA2_HYPERRAM_FULL_TEST=2 (see main.h)')
    choice(name: 'HIL_PROFILE', choices: ['hyperram', 'hyperram_full', 'boot', 'can', 'can_iso', 'usb', 'combined', 'socketcan', 'can_suite', 'usb_buffer', 'trigger', 'sd_log', 'can_tx'],
           description: 'Pass/fail rules: hil/expect/<profile>.rules')
    string(name: 'HIL_SECONDS', defaultValue: '30',
           description: 'Console capture length in seconds (a profile may stop earlier)')
    text(name: 'HIL_CANGEN_CMDS', defaultValue: '',
           description: 'generator_CAN commands sent before flashing, one per line, e.g. "can fd 1m 5m" then "50". Empty: CAN generator not used')
    string(name: 'HIL_USB_SECONDS', defaultValue: '15',
           description: 'combined / socketcan profile: length of the USB CDC echo or SocketCAN receive run during the capture')
    string(name: 'HIL_CAN_BITRATE', defaultValue: '1000000',
           description: 'socketcan profile: nominal bit rate set from Linux (ip link)')
    string(name: 'HIL_CAN_DBITRATE', defaultValue: '5000000',
           description: 'socketcan profile: data bit rate set from Linux (ip link)')
    choice(name: 'HIL_CAN_SUITE', choices: ['smoke', 'full', 'quiet_bus', 'formats', 'bitrates', 'bit_patterns', 'rates_lengths', 'load', 'networks', 'reconfig', 'remote', 'id_esi', 'bus_errors', 'error_moments', 'limits', 'soak'],
           description: 'can_suite profile: scenarios in hil/suites/<name>.suite; HIL_CANGEN_CMDS and HIL_SECONDS are not used')
    choice(name: 'HIL_CAN_CHANNELS', choices: ['both', 'j4', 'j5'],
           description: 'can_suite profile: channels that must receive every frame')
    string(name: 'JLINK_SERIAL', defaultValue: '',
           description: 'J-Link probe serial number (empty: find the probe wired to the board)')
    string(name: 'HIL_BOARD_UID', defaultValue: '002B0007-31395113-39393533',
           description: 'Unique ID of the board to flash, as in board_id.c (default: Rev B #1); "any" accepts any STM32H72x/H73x')
    string(name: 'HIL_CONSOLE_PORT', defaultValue: '/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A50285BI-if00-port0',
           description: 'BusAnalizerII USART1 console (SV1) USB-UART')
    string(name: 'HIL_CANGEN_PORT', defaultValue: '',
           description: 'generator_CAN serial port (empty: its own USB port, or else the only CH340 connected)')
    booleanParam(name: 'STOP_GDB_SERVER', defaultValue: false,
           description: 'Stop a running scripts/jlink-remote.sh GDB server so it frees the probe')
  }

  environment {
    REPOSITORY_URL = 'https://github.com/bogdan-tirzioru/BusAnalizerII.git'
    CUBEIDE_HEADLESS = '/opt/st/stm32cubeide_1.11.0/headless-build.sh'
    GNU_ARM_BIN = '/opt/st/stm32cubeide_1.11.0/plugins/com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.10.3-2021.10.linux64_1.0.100.202210260954/tools/bin'
    PROJECT_NAME = 'firmBoard735'
  }

  stages {
    stage('Clean and checkout') {
      steps {
        deleteDir()
        checkout([$class: 'GitSCM',
          branches: [[name: params.GIT_REF]],
          extensions: [[$class: 'CloneOption', depth: 0, noTags: false, shallow: false]],
          userRemoteConfigs: [[
            url: env.REPOSITORY_URL,
            credentialsId: 'github-bogdan-read',
            refspec: '+refs/heads/*:refs/remotes/origin/* +refs/tags/*:refs/tags/*'
          ]]
        ])
        sh '''#!/usr/bin/env bash
set -euo pipefail
git rev-parse HEAD | tee git-commit.txt
git describe --always --dirty --tags | tee git-describe.txt
'''
      }
    }

    stage('Verify toolchain') {
      steps {
        sh '''#!/usr/bin/env bash
set -euo pipefail
test -x "$CUBEIDE_HEADLESS"
test -x "$GNU_ARM_BIN/arm-none-eabi-gcc"
"$GNU_ARM_BIN/arm-none-eabi-gcc" --version | head -n 1
'''
      }
    }

    stage('Build Debug') {
      steps {
        withEnv(["FIRMWARE_DEFINES=${params.FIRMWARE_DEFINES ?: ''}",
                 "HIL_PROFILE=${params.HIL_PROFILE ?: 'hyperram'}"]) {
          sh '''#!/usr/bin/env bash
set -euo pipefail
bash hil/write_build_config.sh "$PROJECT_NAME/Core/Inc/ba2_build_config.h"
'''
        }
        timeout(time: 15, unit: 'MINUTES') {
          sh '''#!/usr/bin/env bash
set -euo pipefail
rm -rf "$WORKSPACE/.cubeide-workspace"
"$CUBEIDE_HEADLESS" -data "$WORKSPACE/.cubeide-workspace" \
  -import "$WORKSPACE/$PROJECT_NAME" \
  -cleanBuild "$PROJECT_NAME/Debug" 2>&1 | tee cubeide-build.log
'''
        }
      }
    }

    stage('Inspect firmware') {
      steps {
        sh '''#!/usr/bin/env bash
set -euo pipefail
elf=$(find "$PROJECT_NAME/Debug" -maxdepth 1 -type f -name '*.elf' -print -quit)
test -n "$elf"
"$GNU_ARM_BIN/arm-none-eabi-size" "$elf" | tee firmware-size.txt
sha256sum "$elf" | tee firmware.sha256
'''
      }
    }

    stage('Hardware test') {
      when { expression { return params.RUN_HIL == true } }
      steps {
        timeout(time: 60, unit: 'MINUTES') {
          // run_hil.sh holds an flock on the rig for the whole run, so a
          // manual run and a Jenkins run never flash the board at once.
          withEnv([
            "HIL_PROFILE=${params.HIL_PROFILE ?: 'hyperram'}",
            "HIL_SECONDS=${params.HIL_SECONDS ?: '30'}",
            "HIL_CANGEN_CMDS=${params.HIL_CANGEN_CMDS ?: ''}",
            "HIL_USB_SECONDS=${params.HIL_USB_SECONDS ?: '15'}",
            "HIL_CAN_BITRATE=${params.HIL_CAN_BITRATE ?: '1000000'}",
            "HIL_CAN_DBITRATE=${params.HIL_CAN_DBITRATE ?: '5000000'}",
            "HIL_CAN_SUITE=${params.HIL_CAN_SUITE ?: 'smoke'}",
            "HIL_CAN_CHANNELS=${params.HIL_CAN_CHANNELS ?: 'both'}",
            "JLINK_SERIAL=${params.JLINK_SERIAL ?: ''}",
            "HIL_BOARD_UID=${params.HIL_BOARD_UID ?: ''}",
            "HIL_CONSOLE_PORT=${params.HIL_CONSOLE_PORT ?: '/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A50285BI-if00-port0'}",
            "HIL_CANGEN_PORT=${params.HIL_CANGEN_PORT ?: ''}",
            "STOP_GDB_SERVER=${params.STOP_GDB_SERVER ? '1' : '0'}",
          ]) {
            script {
              def rc = sh returnStatus: true, script: '''#!/usr/bin/env bash
set -euo pipefail
elf=$(find "$PROJECT_NAME/Debug" -maxdepth 1 -type f -name '*.elf' -print -quit)
test -n "$elf"
mkdir -p hil-out
"$GNU_ARM_BIN/arm-none-eabi-objcopy" -O ihex "$elf" hil-out/firmware.hex
bash hil/run_hil.sh hil-out/firmware.hex hil-out
'''
              // 3: can_suite found nothing but faults that are on record.
              if (rc == 3) {
                unstable('Only known faults, see hil-out/can-suite.txt')
              } else if (rc != 0) {
                error("Hardware test failed (exit code ${rc})")
              }
            }
          }
        }
      }
    }
  }

  post {
    always {
      archiveArtifacts artifacts: 'cubeide-build.log,git-commit.txt,git-describe.txt,firmware-size.txt,firmware.sha256,firmBoard735/Debug/*.elf,firmBoard735/Debug/*.map,firmBoard735/Debug/*.hex,firmBoard735/Debug/*.bin,hil-out/**',
                       allowEmptyArchive: true,
                       fingerprint: true
    }
  }
}

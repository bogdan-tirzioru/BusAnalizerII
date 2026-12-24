# BA2 feature list

State: 2026-12-24. This is a planning list. Nothing in it is approved for
implementation yet, and proposals are marked as such. New ideas are collected in
the project's shared document first, and this file is updated from it.

BA2 will simulate ECUs on a CAN bus in a hardware-in-the-loop (HIL) test station run by Jenkins, and play back BLF recordings. The main gap is sending: BA2 only receives today.

The status comes from reading the firmware on master (f609335) and from earlier rig results. The order is a proposal. Add a row for each new need.

The Jenkins station can run on Windows or Linux, and both must be supported (Bogdan, 2026-12-23). So every PC tool in this list must run on both.

## Features for HIL and ECU simulation

| No. | Feature | Why HIL needs it | Today | What exists or is missing | Depends on | Asked by |
| --- | --- | --- | --- | --- | --- | --- |
| F1 | Send CAN and CAN FD on J4 and J5 | BA2 must send the messages of the ECUs that aren’t there | Missing | The firmware accepts only listen-only mode and has no send buffers set up | None | Bogdan |
| F2 | Acknowledge frames, and recover when the bus shuts BA2 off | An ECU alone on the bus gets no acknowledge and reports errors | Missing | Not possible in listen-only mode | F1 | Claude's proposal |
| F3 | Simulate ECUs: cyclic messages with changing signals | The ECU under test expects its neighbours to be alive | Missing | python-can can send cyclic messages on Windows and Linux; the ECU models are missing | F1, F2 | Bogdan |
| F4 | Play back BLF files on J4 and J5 | Repeats recorded traffic for the ECU under test | Missing | python-can reads BLF, including CAN FD. Its player uses one channel and can’t leave out the messages the real ECU sends | F5 | Bogdan |
| F5 | BLF playback timed by BA2 from its RAM, started by a Jenkins command with minimal delay | Playback must be as exact as possible | Missing | Required. Estimated error is a few µs on a free bus. See Exact BLF playback below | F1, F2; F10 to check the timing | Bogdan |
| F6 | Jenkins tests for an ECU: send, check the answers, pass or fail | This is the purpose of the station | Partly | Jenkins flashes BA2 and checks reception, on Linux only. No test involves an ECU yet | F3, F8, F9 | Bogdan |
| F7 | Save a BLF recording with each Jenkins build | Shows what happened on the bus when a test fails | Missing | python-can can write BLF; the Jenkins step is missing | None | Claude's proposal |
| F8 | Tell the PC when BA2 loses a frame | A test must not blame the ECU for a frame BA2 lost | Missing | Losses appear only on BA2’s serial console | None | Claude's proposal |
| F9 | Show bus errors on the PC | Tests must detect errors on the bus | Partly | BA2 stores them in trigger recordings only | None | Claude's proposal |
| F10 | Exact times for received and sent frames | Checks cycle times and response times | Partly | A 1 µs clock exists, used only in trigger recordings and SD logs | F1 for sent frames | Claude's proposal |
| F11 | No missed frames after a bus error (HW-018) | Fault tests cause bus errors on purpose | Partly | Open, cause not proven. Retest once BA2 can acknowledge | F2 for the retest | Claude's proposal |
| F12 | Run non-stop and recover from errors without help | Jenkins is sometimes left running non-stop, with nobody there | Missing | BA2 stays stopped after a fatal error, and nothing restarts it. See Non-stop operation below | None | Bogdan |
| F13 | Version and status readable over USB and from the UART console | Each test report should name the firmware used, and a fault is found faster | Missing | Over USB, BA2 reports a fixed number as its version. See Version and status below | None | Bogdan |
| F14 | Windows support, for BA2, every PC tool and the Jenkins station | The test environment is usually Windows | Missing | Windows doesn’t load a driver for BA2 by itself. CAN FD packages for Python exist. See Windows and Linux below | None to receive; F1 to send | Bogdan |
| F18 | AUTOSAR network management (NM): keep the bus awake, let it go to sleep, and wake it | The ECU stays awake or goes to sleep depending on its neighbours’ network management messages | Missing | **To be defined.** No board change needed: the work is software. See AUTOSAR network management below | F1, F2, F3 | Bogdan |
| F19 | DBC files: send and check signals by name | Tests stay readable and survive changes in the message layout | Missing | The DBC files will be provided. The cantools library reads DBC and ARXML; the link to our tests is missing | F1 for sending | Bogdan |
| F20 | Diagnostics (UDS over ISO-TP): read fault codes and run services | Shows which faults the ECU itself has detected | Missing | The Python packages can-isotp and udsoncan cover ISO-TP and UDS without Linux kernel support. The link to our tests is missing | F1, F2 | Bogdan |
| F21 | Valid checksums and message counters in simulated messages | Many ECUs reject messages without them | Missing | **To be defined.** The checksum method, for example an AUTOSAR E2E profile, and the rule for each message are needed | F3, F19 | Bogdan |
| F22 | Fault injection: wrong, late or missing messages, and bus errors on purpose | Shows how the ECU reacts to faults | Missing | See Fault injection below | F1, F3; F5 for exact delays | Bogdan |
| F23 | Gateway mode: BA2 between the ECU and the real bus, changing selected messages | Tests the ECU with real traffic and chosen changes | Missing | Possible on Rev B, runs in BA2 firmware. See Gateway mode below | F1, F2; F21 for changed messages with a checksum | Bogdan |
| F24 | DBC viewer and editor, reused from an open source project | Look up and correct messages and signals without writing code | Partly | SavvyCAN can load a DBC and show signal names and values. It also has an editor, proposed but not chosen yet. See DBC viewer and editor below | None | Bogdan |
| F25 | Time synchronization over CAN (read as AUTOSAR CanTSyn) | ECUs that share a common time expect it from the bus | Missing | A 1 µs clock for received frames exists. Send times are missing. See Time synchronization below | F1, F2, F10 | Bogdan |
| F26 | Update the ECU’s software over CAN (UDS flashing) | Jenkins can load a new ECU version and then test it | Missing | Python packages cover the UDS services and the file formats. The flash sequence of the ECU is needed. See ECU update below | F1, F2, F20 | Bogdan |
| F27 | Read ECU variables and set parameters by name, based on the ELF file (like Vector CANape) | Tests can check values inside the ECU and tune it without a new build | Missing | Open source tools exist for Windows and Linux. The ECU must support it. See ECU variables and parameters below | F1, F2 | Bogdan |
| F28 | Restart BA2 by command, over USB and from the UART console | Jenkins or a person can bring BA2 to a clean start without unplugging it | Missing | BA2 already accepts its own USB commands for trigger recording. The console only prints and reads no input. See Non-stop operation below | None | Bogdan |
| F29 | Supervise CAN, USB, HyperRAM and the supply voltage while running, with all errors readable | The watchdog notices only a hung program, not a part that stopped working or wrong data | Partly | HyperRAM copies have a time limit and an error counter. Wrong data in the HyperRAM isn’t noticed. See Supervision below | F9, F12, F13 | Bogdan |
| F30 | Know why BA2 was reset | After a night run it must be clear whether power, a crash or a command restarted BA2 | Missing | The MCU records the kind of reset, but the firmware doesn’t read it. See Reset reason below | F12, F13 | Bogdan |
| F31 | Local date and time in BA2, taken from the PC | BA2’s errors, resets and recordings can be matched with the Jenkins log | Partly | Code for the MCU’s clock exists but is switched off, and the PC can’t set it over today’s USB connection. See Local time below | None | Bogdan |
| F32 | Read AUTOSAR ARXML files | They describe the whole network, with things a DBC can’t hold | Missing | The cantools library reads them. See AUTOSAR messages below | F19 | Bogdan |
| F33 | Container messages: several small messages in one CAN FD frame | Without this, such frames can’t be read or simulated | Missing | cantools supports them. The link to our tests is missing | F32 | Bogdan |
| F34 | AUTOSAR sending rules: in cycles, on change or both, with a minimum gap | A simulated ECU must follow them, or the real ECU reports a timeout | Missing | PC software that we write ourselves. See AUTOSAR messages below | F3; F32 for the rules | Bogdan |
| F38 | Several BA2s on one PC | Stations often have more than two CAN buses | Partly | Each BA2 has its own serial number, but the test scripts use the first one they find. Needed: a station file that says which serial number and channel is which bus, and a common time (F31) | F14, F31 | Claude's proposal |
| F39 | Test report for each Jenkins build | Shows at a glance what failed and why | Missing | For each test: the result, ECU and BA2 versions, BA2 errors and resets, a link to the BLF recording, and a plot of the important signals | F6, F7, F13, F19 | Claude's proposal |
| F40 | Simulate all other ECUs from the DBC or ARXML | Name the ECU under test, and all its neighbours are simulated without setting up each message by hand | Missing | PC software. Works only if the file names the sender and cycle time of each message. Missing values go into a small extra file | F3, F19, F34; F21 for checksums | Claude's proposal |
| F41 | Support the common files of the Vector tools | Vector tools are popular, so existing files can be used with BA2, and BA2’s results can be opened in CANoe or CANape | Missing | Free libraries read most data files. CANoe projects can’t be run; CAPL scripts are F42. See Vector files below | None | Bogdan |
| F42 | Run existing CAPL scripts with BA2, translated to Python | Some scripts already exist and should not be written again | Missing | Possible for a part of CAPL. No ready-made tool found. See CAPL scripts below | F1, F3, F19; F20 for diagnostic scripts | Bogdan |
| F43 | An AI can easily use and control BA2 | An AI can write tests, run them and explain failures without special knowledge of BA2 | Partly | Claude already uses the rig through scripts and Jenkins, but there is no common way to control BA2. See Control by an AI below | F13, F14; F1 to send | Bogdan |
| F44 | Create a crude ARXML from a DBC | Some ECUs come only with a DBC, and some tools need an ARXML | Missing | The free tool canmatrix converts, but loses data. See AUTOSAR messages below | F19, F32 | Bogdan |
| F45 | Python support: one BA2 package for Windows and Linux | Tests are short Python scripts that run by hand and in Jenkins | Partly | The rig scripts are Python, but partly Linux only. A package that finds BA2, sends, receives and uses signal names is missing. It is also the base for F43 | F14; F1 to send; F19, F32 for signal names | Bogdan |
| F46 | Termination of J4 and J5 switched by software | BA2 fits any bus without soldering, and a test can set it | Missing | Fixed on Rev B (HW-010). Needs the next board. See Next hardware below | Rev C | Bogdan |
| F47 | Digital and analog inputs and outputs | A test can set and measure the ECU’s pins in exact time with the CAN messages | Missing | Needs the next board, new firmware and Python functions. See Next hardware below | Rev C; F10, F45 | Bogdan |
| F48 | LIN, as master and as slave | Simulates or tests the LIN devices connected to an ECU | Missing | Needs the next board and new firmware. BA2’s USB protocol carries only CAN. See Next hardware below | Rev C; F45 | Bogdan |
| F49 | Bus load shown on the PC | Shows whether a simulation or an ECU fills the bus too much | Missing | Feasible on Rev B, software only. See Feasibility below | F45; F8, F9 to count errors | Bogdan |
| F50 | CAN FD at 8 Mbit/s | Needed for ECUs with a data rate above 5 Mbit/s | Missing | On Rev B, J5 can by its datasheet, J4 is guaranteed only up to 5 Mbit/s. See Feasibility below | F1 to send; Rev C for J4 | Bogdan |
| F51 | Exact common time for several BA2s | Frames from more than two buses can be put in the right order | Missing | Looks feasible on Rev B over USB, without a cable. See Feasibility below | F10, F38 | Bogdan |
| F52 | Emulate an ECU on the BA1 board, starting from the generator code | BA2 and its tests can be checked without a real ECU | Partly | The generator already sends, receives, acknowledges and destroys frames. It doesn’t answer messages yet. See ECU emulation on BA1 below | None; F1 to test the answers with BA2 | Bogdan |

## Proposed order

1. **Basic functions first (Bogdan, 2026-12-23):** a Jenkins job on Windows and on Linux sends and receives CAN frames with BA2 (F1, F2, F14), with signals by name from a DBC or ARXML file (F19, F32), all from Python (F45). The emulated ECU on BA1 answers BA2 (F52, level 1). Then retest F11
2. Exact times, lost frames, bus errors and bus load (F49) reported to the PC, recovery from errors and restart, version and status by command (F10, F31, F8, F9, F12, F29, F30, F28, F13)
3. BLF playback from BA2’s RAM (F5, F4)
4. ECU simulation, other Vector files, crude ARXML from a DBC, AUTOSAR messages and time synchronization (F3, F40, F41, F44, F33, F34, F25)
5. Jenkins tests with an ECU, test reports, several BA2s on one PC with a common time (F6, F7, F39, F38, F51)
6. Diagnostics, ECU update, ECU variables and fault injection (F20, F26, F27, F22)
7. Gateway mode, because it needs a change to the rig (F23), and CAPL scripts, because they build on most of the PC tools (F42)
8. With the next board: switched termination, digital and analog inputs and outputs, LIN, and 8 Mbit/s (F46, F47, F48, F50)

**Step 1 is finished when** the same Jenkins job passes on a Windows PC and on a Linux PC (proposal):

- It finds BA2 and opens J4 and J5 without manual steps.
- It sends classic CAN and CAN FD frames on J4 and receives them on J5, then the other way round.
- It receives frames from the CAN generator.
- It compares every frame, and the build fails if one is missing, wrong or doubled.
- After a bus fault, BA2 sends and receives again without being unplugged.
- A test sets and checks signals by name, for example EngineSpeed = 3000. The same test passes with a DBC and with an ARXML of the same network.
- The tests are Python scripts. The same script runs by hand and in Jenkins, on Windows and on Linux.

**Bit rates for the step 1 tests:**

1. Classic CAN at 1 Mbit/s, the usual default (Bogdan, 2026-12-23). The Python package (F45) uses it when a test names no bit rate.
2. CAN FD at 1M/2M, used by the ECUs today.
3. Classic CAN at 500 kbit/s, the usual lowest rate.
4. CAN FD at 1M/5M, as an extra.

**Can the Rev B board do step 1?** Estimate: yes, without a new board. It comes from the pin audit, the firmware and the datasheets. Sending has not been tried on the board yet.

- **Send path:** the send pins of J4 and J5 are connected to transceivers that can send at 5 Mbit/s.
- **Send buffers:** the CAN memory has room for 7 of the largest CAN FD frames per channel, with today’s receive buffers unchanged.
- **Power, to be measured:** the J5 transceiver alone needs about 150 mA while sending at 5 Mbit/s, 200 mA at most. BA2 tells the PC that it needs only 100 mA in total. This value must be raised in the firmware, and the real current measured.
- **Processor load, to be measured:** about 50 to 60% when both channels receive at full load. Sending adds to it.
- **Termination:** both channels have a fixed one. On a bus that already has two, remove R30/R38 (J4) or R31/R39 (J5) (HW-010).
- **Isolation:** J5 is not really isolated on Rev B (HW-002). Don’t rely on it when the ECU has a different ground.

**Can the Rev B board do all features?** Estimate for the first 45 features (F1 to F45), from the documents and the firmware. Nothing here was tried on the board.

| Rev B | Features | Remark |
| --- | --- | --- |
| Yes, the work is on the PC | F3, F4, F6, F7, F18 to F21, F24, F26, F27, F32 to F36, F39 to F45 | They need BA2 to send (F1, F2) and nothing more from the board. F18 and F21 are still to be defined |
| Yes, with new firmware | F1, F2, F8, F9, F10, F12, F13, F14, F16, F28, F30, F31 | Reset notes and the clock are lost without power, because there is no battery |
| Yes, with a limit | F5 | About 130 s of a 500 kbit/s bus fits in the whole HyperRAM. Longer logs need refilling from the PC during playback |
| Yes, with a limit | F15 | The processor load decides. Compiler optimization comes first |
| Yes, with a limit | F22 | Wrong, late and missing messages and bus errors work. Short circuits and broken wires need relays |
| Yes, with a limit | F23, F25 | The gateway and the local time master use both channels, so none is left for a third bus. The rig needs two separate buses |
| Yes, with a limit | F29 | 3.3 V and temperature can be measured. The 5 V and the isolated 5 V can’t |
| Not sure | F11 (HW-018) | The cause is not proven. It may be a property of the MCU’s CAN controller. Retest when BA2 can acknowledge |
| Needs parts | F17, F38 | F17 needs the microSD slot fitted, F38 a second BA2 |
| No | F37 | Rev B has no Ethernet. It is possible from the PC with a converter |

**Added later:** F46 to F48 need new hardware, so Rev B can’t do them.

F49 and F51 look feasible on Rev B, F50 only on J5. See Feasibility of F49 to F51 below.

**When features run together:** playback, the USB buffer, trigger recording and SD logging share the 16 MB HyperRAM. They also share one processor, so the load must be measured with the real combination.

F24 depends on nothing and can be done at any time. F15 to F17 come later. F35 to F37 are exotic: nobody needs them now, but they stay on the list (Bogdan, 2026-12-23).

**Applies to every step:** F43 (control by an AI). Each PC feature gets its Python function and its command when it is built, not afterwards.

**To be defined:** F18 (AUTOSAR network management) and F21 (checksums and counters) get a place in the order once they are specified (Bogdan, 2026-12-23). Until then, the gateway (F23) can pass, block or change messages, but a changed message keeps its old checksum.

## Other features

| No. | Feature | Why | Today | What exists or is missing | Depends on | Asked by |
| --- | --- | --- | --- | --- | --- | --- |
| F15 | More short frames per second | Buses full of short frames | Partly | About 14,850 frames/s per channel, then frames are lost. Compiler optimization hasn’t been tried | None | Claude's proposal |
| F16 | Firmware update over USB | Updates a station without the J-Link debugger | Missing | Every update needs the J-Link | None | Claude's proposal |
| F17 | SD logging without a PC, with a choice of bit rate and real date and time | Records where there is no PC | Partly | Logging is written but untested. It always uses 1M/5M and has no date | microSD slot fitted | Claude's proposal |
| F35 | Exotic: secured messages (AUTOSAR SecOC) | Some ECUs accept only messages with a valid signature | Missing | Needs the keys, usually a test key from the ECU supplier | F3, F32 | Claude's proposal |
| F36 | Exotic: read the ECU’s log messages (AUTOSAR DLT) | Shows what the ECU software reports during development | Missing | PC software. Not looked into yet | F1, F2 | Claude's proposal |
| F37 | Exotic: SOME/IP and diagnostics over IP | ECUs with automotive Ethernet | Missing | BA2 has no Ethernet. Possible from the PC with a converter | Ethernet converter | Claude's proposal |

## Windows and Linux (F14)

See also Control by an AI (F43) for how the PC tools are used.

The proposal is to write all our PC tools on [python-can](https://python-can.readthedocs.io/en/stable/plugin-interface.html). They then run on both systems, and only the interface name changes: SocketCAN on Linux, a CAN FD package on Windows. This comes from documentation and package code. Nothing has been tried on Windows.

**What we have to write**

- **BA2 firmware:** a USB description that makes [Windows load its own WinUSB driver](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/automatic-installation-of-winusb). Windows 8 and later then need no driver installation. BA2 has two USB interfaces, and each needs an entry.
- **Trigger recording tool:** a Windows version, because `ba2_capture.py` uses a Linux-only USB call.
- **Our test scripts:** they must use python-can, not SocketCAN directly.

**Jenkins station on both systems**

Today the Jenkins job and the test scripts run only on Linux:

| Part | Linux only because | Proposal |
| --- | --- | --- |
| Jenkinsfile and the start and flash scripts | They are written for the bash shell | Move the steps into Python, and let the Jenkinsfile start Python on either system |
| Finding the boards and reading the serial ports | They use Linux device paths and Linux serial calls | Use the pyserial package |
| CAN checks | They use SocketCAN and the Linux `ip link` command | Use python-can, which also sets the bit rate |
| Firmware build | The path to STM32CubeIDE is a Linux path | Keep building on one Linux PC, and give the station the finished firmware file |

New ECU tests (F6) should be written this way from the start. The existing reception tests can follow. To prove it, the same test must pass on a Windows station and on a Linux station.

**What we can reuse on Windows**

| Tool | CAN FD with BA2’s USB protocol | Catch |
| --- | --- | --- |
| [python-can-gs-usb-fd](https://pypi.org/project/python-can-gs-usb-fd/) (proposed for Python) | Yes. BA2’s USB ID is in its device list, and it can open a channel in listen-only mode | Very new: version 0.2.0 is from November 2026 |
| [python-can-candle](https://pypi.org/project/python-can-candle/) (second choice) | Yes, and several channels | Not checked whether it recognizes BA2 |
| [CANgaroo](https://github.com/Schildkroet/CANgaroo) (proposed for viewing) | Yes, according to its page. It also decodes DBC files and runs Python scripts | No BLF or command line mentioned. A [fix for CAN FD on several channels in Windows](https://github.com/OpenAutoDiagLabs/CANgaroo/pull/36) exists; not checked which release has it |
| SavvyCAN | No. A [Windows addition for this protocol](https://github.com/Tom-evnut/SavvyCAN/pull/20) exists in a fork, for classic CAN only | Still usable on Windows to edit DBC files |
| python-can’s own gs\_usb driver | No, classic CAN only |  |

**Still to check**

- CANgaroo’s source code could not be opened. So it is open how it finds a device, whether it can start BA2 in listen-only mode, and whether its code could serve the Python tools. BA2 refuses any other mode until F1 is done.
- Playback started or timed by a Windows PC is probably less exact than on Linux. This is one more reason to time it in BA2 (F5).

## Control by an AI (F43)

An AI must have easy access to BA2’s code and be able to control BA2 (Bogdan, 2026-12-23). What is good for an AI also helps people and Jenkins: one clear way to do each thing. The proposal has four layers:

1. **One Python package for BA2,** for Windows and Linux: open, send, receive, play a BLF, read status and errors, restart.
2. **One command, `ba2`,** with the same functions, for example `ba2 status --json`. It returns data that a program can read, clear error messages and a clear pass or fail.
3. **An MCP server,** a small program that lets AI tools such as Claude call these functions directly.
4. **Instructions for an AI in the repository:** how to build, flash and test, where things are, and the rules to follow. There is none today.

**What makes it easy for an AI** (ideas)

- **Names, not bytes:** “set EngineSpeed to 3000” instead of an ID and hex data, using the DBC, ARXML, ODX and A2L files.
- **BA2 describes itself:** one call returns what is connected: channels, bit rates, known messages, ECU and what is allowed.
- **Answers, not raw traffic:** a bus carries thousands of frames per second, far too many for an AI to read. The tools answer questions such as “when did this signal change?” or “which message is missing?”.
- **Complete steps:** “send this and wait up to 100 ms for that answer” is one call.
- **One package per failure:** recording, signal plot, ECU fault codes, versions and BA2 errors together, so an AI can explain what happened.

**Limit:** an AI needs seconds to react. It prepares and evaluates the test, while the PC and BA2 do everything that depends on time.

**Safety:** an AI can make mistakes, and sending on a real ECU has effects.

- Reading is always allowed. Sending works only on the buses that the station file permits.
- Updating an ECU (F26), changing its parameters (F27) and flashing BA2 need a person’s approval, or a station marked as free for tests.
- Every command is written to a log with the time and who sent it.
- A stop command ends all sending at once. BA2 also stops sending when the PC program goes away.

**Without hardware:** a simulated BA2 lets an AI or a developer try scripts before they run on the station.

## ECU emulation on BA1 (F52)

The BA1 board behaves like an ECU, starting from the generator code (Bogdan, 2026-12-23). The levels are a proposal, and each one serves a step of the proposed order:

| Level | What the emulated ECU does | Tests |
| --- | --- | --- |
| 1 | Sends cyclic messages, reacts to received signals, and answers a request after a set time | Step 1: sending, receiving, DBC, Python |
| 2 | Goes to sleep and wakes up with the bus, and reports a timeout when a message is missing | Step 4: ECU simulation, network management |
| 3 | Answers diagnostics (UDS): fault codes, data, and a pretended software update | Step 6: F20, F26 |
| 4 | Offers variables over XCP | Step 6: F27 |

**Faults on command:** late, wrong or missing answers, and a sudden restart. This proves that a test really fails when the ECU is faulty.

**What the generator already has:** sending with exact timing, a second CAN controller that receives and acknowledges, bus errors on purpose, and commands over USB and UART.

**What is missing:** reacting to received messages. Today it only checks its own frames.

**How:**

- One firmware with two modes, generator and ECU, switched by a command. So Jenkins can use both without flashing.
- The messages come from the same DBC or ARXML as the test. The PC loads them into BA1 as a small table, so another ECU doesn’t need new firmware.

**Limits:**

- About 43 KB of the 128 KB program memory are free. That should be enough for levels 1 and 2. Levels 3 and 4 may need a build with optimization.
- In one mode at a time, BA1 is either the generator or the ECU. Load and ECU together need a second BA1.
- The emulated ECU follows our own understanding of the standards. If we misread one, BA2 and BA1 can agree and both be wrong. A real ECU stays necessary at the end.

## Non-stop operation (F12)

Jenkins is sometimes left running non-stop, so BA2 must recover from errors by itself (Bogdan, 2026-12-23).

**Two builds of the same firmware** (Bogdan, 2026-12-23), chosen with one switch in `main.h`:

- **Development:** BA2 stops at the error, so it can be examined with the debugger. This is today’s behaviour.
- **Production:** BA2 restarts by itself, as described in the table.

BA2 reports which build it runs, together with its version (F13), so a station can refuse a development build.

| What can go wrong | Today | Proposal |
| --- | --- | --- |
| The firmware hangs or crashes | BA2 stops in an endless loop until someone unplugs it | A watchdog, a timer in the MCU that restarts BA2 within a few seconds |
| Start-up fails, for example USB | BA2 stops and prints the error on the serial console | Restart. After three failed starts, try again once a minute, and print the error each time |
| The CAN bus fails, or the ECU loses power | BA2 only listens, so it can’t be shut off the bus | Once it sends: rejoin the bus by itself (F2) |
| USB drops out | Not tested without a power loss | BA2 and the PC tools connect again by themselves |
| BA2 doesn’t answer at all | Someone must unplug it | Jenkins switches its USB power off and on, with a USB hub that can do this |

**Restart by command (F28)**, in both builds (Bogdan, 2026-12-23):

- **Over USB:** a small PC tool for Windows and Linux sends the command, and Jenkins can call it. BA2 handles it in the USB interrupt, so it works even when the main program hangs.
- **UART console:** typing `reset` restarts BA2. The console needs an input for this, and it then also offers `version` and `status`.
- **After a stop in the development build:** interrupts are off then, so USB can’t answer. The stop loop should therefore still read the console, so that `reset` works there too.
- After a restart, USB disconnects and comes back. The PC tool waits until BA2 is ready and checks the version.

If neither command gets an answer, the watchdog or the USB power switch remains.

**No hidden restarts:** after a restart, BA2 reports the reason and counts it. The running test is marked as invalid and repeated, not passed. The settings are sent again before the next test.

**How to prove it:** a run of at least 72 hours at a realistic load, and tests that cause each error on purpose. The longest test on the rig so far takes about 13 minutes.

## Supervision (F29)

BA2 supervises CAN, USB, HyperRAM and its supply voltage, and every error can be read (Bogdan, 2026-12-23). Being transparent is important: BA2 never hides or repairs an error silently. How to do it is a proposal: each part gets a check that costs little, and only that part is restarted.

| Part | What BA2 watches | What BA2 does |
| --- | --- | --- |
| CAN, each channel | Bus state, error counters, a bus line stuck at one level, frames that can’t be sent in time | Restarts only that channel and reports it. The other channel keeps running |
| USB | Whether the PC still talks to BA2 and collects data | Keeps receiving into the RAM buffer. If USB stays dead, restarts only USB |
| HyperRAM | A checksum on each stored block, copies that take too long, and a small test area that is written and read back every few seconds | Marks the block as damaged and never sends it on as good data. After repeated errors, reports the HyperRAM as faulty |
| Main program | Each part reports that it is alive, and only then is the watchdog reset | The watchdog restarts BA2 |

- **A silent bus is not an error.** The ECU may be off or asleep, so BA2 only reports how long the bus has been silent. The test decides.
- **Order of recovery:** first restart the part, and restart the whole BA2 only if that fails.
- **In the development build,** BA2 reports the fault and stops, as for other errors.
- **HyperRAM checks must stay small,** because reading it slightly disturbs reception on J4 (HW-016). The checksum’s processor cost must be measured.

**Supply voltage**

| Voltage | On Rev B | Proposal |
| --- | --- | --- |
| 3.3 V | The MCU can measure it with its internal reference, without a hardware change. The firmware doesn’t do this yet | Measure it all the time, keep the lowest and highest value, and report values outside the limits |
| Deep drop of the 3.3 V | The MCU has a built-in detector, not used today | Log the drop, and after a restart report “low voltage” as the reason |
| 5 V from USB, and the isolated 5 V of J5 | Not connected to a measuring input | Planned for the next revision, see Next hardware below |
| MCU temperature | Internal sensor, not used today | Measure it all the time and show the current and highest value in status. Warn at a first limit. At a second limit, log the error and stop sending in a controlled way |

The sensor measures the chip itself, so it reads higher than the air around it, and it is only accurate to a few degrees. The limits must come from the MCU datasheet, because the allowed temperature is lower at high clock speeds, and BA2 runs at 528 MHz. A long run on the rig then shows the normal value. A slow rise over weeks can point to a blocked enclosure.

**Error log**

- BA2 keeps a list of the last errors: time, part, what happened, and what BA2 did about it.
- The list survives a restart, but not a loss of power. The PC therefore reads it regularly.
- The command `errors` shows it over USB and on the console, next to `version` and `status`.
- Jenkins stores it with each test. A test during which BA2 had an error is marked, even if the ECU passed.

Every fault is counted and shown in `status` (F13).

## Reset reason (F30)

BA2 must be able to tell why it was reset (Bogdan, 2026-12-23). It reads the reason at each start, before anything else, prints it on the console and shows it in `status`.

| Reason | How BA2 knows |
| --- | --- |
| Power was switched on, or the supply dropped | Reset flags in the MCU |
| Reset pin, for example the debugger | Reset flags in the MCU |
| Watchdog, after a hang | Reset flag, plus a note of which part stopped answering |
| Command over USB or console | The firmware notes who asked before it restarts |
| Fatal error or crash | The firmware notes the place in the code and the error before it restarts |
| Recovery by the supervision (F29) | The firmware notes the part and its error |

The firmware keeps these notes in a memory area that survives a reset. For each reset it stores the reason, how long BA2 had been running, and a counter for each kind.

**Limit:** Rev B has no battery, so the notes are lost when the power goes away. After that, BA2 can only report “power on”. The PC tools keep the history, because Jenkins reads it before and after each test.

## Local time (F31)

BA2 takes its date and local time from the PC (Bogdan, 2026-12-23). The proposal:

- **Setting it:** the PC tools for Windows and Linux send the time when they connect, and again every minute. A crystal alone drifts by about 1 to 2 seconds a day.
- **Time zone:** the PC sends the universal time (UTC) and the difference to local time. BA2 stores UTC and shows local time, so the change to summer time doesn’t make the log jump.
- **Accuracy:** about 1 ms to the PC, by estimate. That is enough to compare logs.
- **Frame times stay separate:** CAN frames keep the 1 µs clock, which never jumps. BA2 notes which clock value belongs to which time, so a recording can show both.
- **Before the PC has set it:** BA2 shows “time not set” and the time since the start, never a wrong date.

The clock keeps running through a reset, but not without power, because Rev B has no battery. The same time is used for the error log (F29), the reset reason (F30), file dates on the SD card (F17), and as the start value when BA2 is time master (F25).

## Version and status (F13)

The same information over USB and on the console, with the commands `version` and `status` (Bogdan, 2026-12-23). The proposed content:

| Command | Shows |
| --- | --- |
| `version` | Firmware version, Git commit, development or production build, board serial number |
| `status`, BA2 | Time since the start, number of restarts, reason for the last restart, last error |
| `status`, each CAN channel | On or off, bit rates, bus state, frames received and sent, frames lost, bus errors |
| `status`, load | Processor load, how full the buffers are, USB state |

Jenkins reads both before and after each test and stores them with the results. If BA2 restarted or lost frames during a test, the report shows it.

## Exact BLF playback (F5)

The log waits in the HyperRAM, the next frames wait in internal RAM, and the next one is already loaded in the CAN controller. A hardware timer releases each frame. All figures below are estimates until measured.

**Start:** a command from Jenkins starts the playback (Bogdan, 2026-12-23). The log is loaded into BA2 before that, so the command only says go. Its delay moves the whole playback, not the spacing between frames. BA2 reports the exact start time, so a test can measure the ECU’s answers from it.

| Timing | Estimate |
| --- | --- |
| Error of a frame’s start on a free bus | About 1 to 5 µs |
| Start after a command from the PC | Usually below 1 ms, sometimes several ms, because of the operating system and USB |
| Extra wait when another node is sending | Up to one frame, 0.15 to 0.27 ms, or longer behind higher-priority messages |

The last row is how CAN works, so no design avoids it. The playback timer must also have a higher interrupt priority than USB, which has the highest today.

**How long a log fits in RAM**, at 80 bytes per frame:

| Memory used | Frames | Both channels full, FD 1M/5M, 64 bytes | One 500k bus at about 40% load |
| --- | --- | --- | --- |
| Internal RAM, 64 KiB | 800 | 0.06 s | 0.5 s |
| HyperRAM, SD card part (3.9 MiB) | 51,600 | 3.7 s | 32 s |
| HyperRAM, all 16 MiB | 209,000 | 15 s | 130 s |

Using the SD card part keeps the USB buffer and the trigger recording. Using all 16 MiB switches them off.

**Longer logs:** the PC converts the BLF file and fills the RAM before the start. It then refills over USB while BA2 plays, and BA2 reports how much space is free.

- Full load on both channels needs about 1.1 MB/s. The USB link carried about 4.5 MB/s in a 10-minute test.
- With the SD card part, the PC can pause for about 3 s at full load. If the RAM still runs empty, BA2 must stop and report it, not play late.

**Limits:**

- Playback can’t be more exact than the times in the BLF file, which are stored in steps of 10 µs or 1 ns.
- Reading the HyperRAM slightly disturbs reception on J4 at 5 Mbit/s: about one lost frame per 90 MB read (HW-016).

## AUTOSAR messages (F32, F33, F34)

All three are PC software for Windows and Linux. BA2 only sends and receives the frames.

- **ARXML files (F32):** the free library [cantools](https://cantools.readthedocs.io/en/latest/) reads the ARXML versions 3 and 4 and DBC files in the same way, so tests use signals by name with both. An ARXML can also contain the checksum settings and mark the network management messages. That may answer what F18 and F21 still need.
- **Container messages (F33):** cantools can pack and unpack them. Our simulation must also decide when a container is sent: when it is full, after a time limit, or when an urgent message is inside.
- **Sending rules (F34):** cyclic, on change, or both, with repetitions and a minimum gap. For received messages, the simulated ECU also checks timeouts. Tests can break these rules on purpose (F22).

**DBC and ARXML are both supported.** A test uses the same signal names with either file.

**Crude ARXML from a DBC (F44):** [canmatrix](https://pypi.org/project/canmatrix/) 1.3.3 was tried on 2026-12-23 with a small made-up DBC of three messages, exported as ARXML 4.1.0:

- **Kept:** message IDs, lengths, CAN FD, signal positions, units, value names, senders and receivers.
- **Lost or wrong:** cycle times and multiplexing were lost, a signed signal came back as unsigned, and a factor of 0.25 became 0.2.
- **Not readable by cantools:** it refused the exported file.

**Proposal:** our own small converter, or a corrected canmatrix export. Each new ARXML is read back and compared with the DBC, and any difference is reported.

**Limit:** a DBC has no standard place for container messages, checksum settings or network management details, so the crude ARXML can’t contain them unless someone adds them. Our own tests can use the DBC directly. The ARXML is for tools that need one, and it is marked as generated.

**To check with a real file:** ARXML files differ a lot between car makers and tools, so cantools must be tried with one of yours.

## Vector files (F41)

Vector tools are popular, so BA2’s PC tools must support some of their files (Bogdan, 2026-12-23). Which ones is a proposal:

| File | Contains | Support | With |
| --- | --- | --- | --- |
| BLF | Recordings | Read and write | [python-can](https://python-can.readthedocs.io/en/stable/file_io.html). It reads CAN messages and error frames and ignores other content |
| ASC | Recordings as text | Read and write | python-can |
| DBC | Messages and signals | Read; edit with F24 | cantools |
| CDD | Diagnostics | Read, to be tried with a real file | cantools |
| A2L | ECU variables for CANape | Read and update | a2ltool, pyXCP or pycangui |
| MF4 | Measurements, for example from CANape | Later | The asammdf package. python-can replays only its own MF4 files |
| CANoe project | Simulation and tests | No | It runs only in CANoe. For its CAPL scripts, see F42 |

ARXML, ODX and A2L are open standards that the Vector tools also use.

**How to check it:** open a BLF recorded with BA2 in a Vector tool, and play a BLF from CANoe with BA2. Real files from your projects are the best test data.

## CAPL scripts (F42)

Some CAPL scripts already exist, and they should run with BA2 (Bogdan, 2026-12-23). The proposal is a translator with two parts:

1. It reads the CAPL file and turns it into Python when the test starts. The CAPL file stays unchanged, so the same script still works in CANoe.
2. A Python library offers the CAPL functions, such as `output()`, timers and signal access, on top of python-can and cantools.

The Python code can also be saved, for scripts that you want to continue in Python only.

| CAPL part | Difficulty |
| --- | --- |
| Variables, functions, loops, `on message`, `on timer`, `on start`, `output()` | Easy |
| Signals by name from the DBC | Medium, with cantools |
| Test cases and `testWaitFor...` functions | Medium. CAPL waits inside a test while other events go on |
| System and environment variables | Medium, kept inside our tool |
| Diagnostic functions with a CDD | Hard, needs F20 |
| Panels, encrypted files, and functions from Vector or your own DLLs | Not possible, or only by rewriting them |

**What exists already:** no ready-made CAPL to Python tool was found. [capl-playground](https://github.com/oldrev/capl-playground) is an experimental open source CAPL compiler that runs a small part of CAPL in a browser. It can serve as an example for reading CAPL. It has no signals by name and no test cases.

**Limits:** timing on the PC is about 1 ms at best, so scripts with exact timing must use BA2’s own functions. A translated script must first be compared with CANoe: same input, same messages on the bus.

**Simpler way for a few scripts:** Claude rewrites each CAPL script in Python by hand, with python-can and cantools. The translator is worth building only if there are many scripts, or if the same scripts must keep running in CANoe too.

**First step:** count which CAPL functions the existing scripts really use. That shows how much work it is, and it needs only the script files.

## AUTOSAR network management (F18)

**To be defined.** Needed to specify it: the NM message IDs, cycle times and timeouts of the ECUs, and whether they use partial networking. These usually come from the ARXML or DBC file.

The Rev B hardware is enough for J4 and J5 to take part in bus sleep and wake-up. This comes from the datasheets and the pin audit, and is not tested on the board.

|  | J4 | J5 (isolated) |
| --- | --- | --- |
| Transceiver | TJA1044GT/3 | ADM3055E |
| Standby controlled by the MCU | Yes, pin PF8 | Yes, pin PD3 |
| Notices a wake-up on the bus while in standby | Yes | Yes |
| Leaves standby by itself | No, the firmware must do it | No, the firmware must do it |

- **Keep awake, sleep and wake the ECU:** BA2 sends the management messages, stops sending them, or sends again. This is software only, once sending works.
- **Notice that the ECU wakes the bus:** BA2 stays powered from USB, so it can simply keep listening. Transceiver standby is optional, and the firmware only sets it at start-up today.
- **Limit:** BA2 can’t wake an ECU that wakes only from its ignition input.
- Where it runs: the proposal is to run the AUTOSAR NM logic on the PC, next to the simulated ECUs (F3). BA2’s firmware then needs nothing beyond F1 and F2.

## Fault injection (F22)

- **Wrong, late or missing messages:** PC software, once sending works. Exact delays below about 1 ms need F5.
- **Bus errors on purpose:** new BA2 firmware. The BA1 generator already destroys chosen frames by driving its CAN transmit pin, and that method can be ported.
- **Limit:** hitting one exact bit in a frame is not planned, because the MCU’s CAN controller doesn’t support it.

## Gateway mode (F23)

The gateway runs in BA2, because the added delay must stay under 1 ms (Bogdan, 2026-12-23). The PC loads the rules before the start: which messages to pass, block or change. BA2 then applies them alone, including new checksums and counters for changed messages (F21).

Rev B can do it: J4 and J5 have separate CAN controllers, transceivers and bit rates. BA2 must receive a whole frame before it can send it on, so a delay can’t be avoided.

| Runs in | Added delay per message | Notes |
| --- | --- | --- |
| BA2 firmware | About 0.2 to 0.3 ms | One frame length: 0.15 ms for 64 bytes at FD 1M/5M, up to 0.27 ms for 8 bytes at 500k. Plus an estimated few hundredths of a ms in BA2 |

The delays are estimates and assume the other bus is free. If it is busy, the message also waits its turn.

**Is the 1 ms limit reachable?** By estimate, at 500 kbit/s, which is usually the slowest bus (Bogdan, 2026-12-23):

- Free bus: yes, about 0.2 to 0.3 ms.
- Another message is just being sent: yes, about 0.5 to 0.6 ms.
- Many higher-priority messages in a row: not guaranteed. Low-priority messages wait on any CAN bus, with or without BA2.
- A slower bus, such as 125 kbit/s, can’t meet the limit. One 8-byte message alone takes about 1 ms there.

The firmware must send waiting messages in priority order. It should also measure the delay of each message, so a test can fail when it goes above 1 ms.

**How:** with interrupts. A received message triggers an interrupt, which applies the rule and passes the message to the other CAN controller. The gateway interrupt needs a higher priority than USB, which has the highest today.

**What changes for the ECU:** BA2 acknowledges frames on each side itself. A sender gets its acknowledge even if the message never reaches the other side, and bus errors don’t cross over.

**Termination:** both channels have fixed 120 Ω class termination (HW-010). On a real bus that already has two terminators, remove BA2’s resistors on that side.

**On the test rig:** J4 and J5 share one bus today. Gateway mode there would send each frame back onto the same bus.

- The gateway needs two separate, terminated buses: for example one generator CAN port with J4, the other with J5.
- With the buses split, the tests that expect the same frames on J4 and J5 no longer work, nor does J5 checking what J4 sends.
- So the rig needs a way to switch between one bus and two, or a second setup.

## Time synchronization (F25)

Bogdan asked for time sync support. This is read as [AUTOSAR time synchronization over CAN](https://www.autosar.org/fileadmin/standards/R25-11/CP/AUTOSAR_CP_SWS_TimeSyncOverCAN.pdf). The time master sends a SYNC message, notes exactly when it left, and sends that correction in a follow-up message. The other nodes set their clock from the two.

The proposal is to run it in BA2, because a PC doesn’t know exactly when a message left. BA2 must support three roles, chosen per test (Bogdan, 2026-12-23):

- **Master:** BA2 is the source of the time for all ECUs. It uses its own clock, which the PC can set before the test.
- **Slave:** BA2 follows the time on the bus, and tests can compare the ECU’s time with it.
- **Local master:** BA2 follows the time on one channel and passes it on as master on the other. This is read as AUTOSAR’s time gateway. If the main master disappears, BA2 keeps the time going and marks it as no longer synchronized to the main master.

The local master role needs J4 and J5 on separate buses, like the gateway (F23). Wrong, late or missing time messages can be part of fault injection (F22).

**What it changes in other features**

- **BLF playback (F5):** recorded time messages carry the old time. Playback needs the choice to leave them out and let BA2 send new ones.
- **Gateway (F23):** passing time messages on unchanged makes the ECU’s time wrong by the gateway delay, about 0.2 to 0.6 ms. In gateway mode, BA2 must therefore act as local master for them.
- **Checksums (F21):** the CRC in the time messages is optional. If your ECUs use it, BA2 must calculate it.

**Needed to specify it:** the time domains, message IDs, sending period, and whether CRC or secured messages are used. These usually come from the ARXML file.

## Diagnostics (F20)

The ECUs usually come with an ODX or CDD file (Bogdan, 2026-12-23). These files give the names of the fault codes, data and services, so a test can ask for “supply voltage” instead of a number.

- **ODX or PDX:** the free package [odxtools](https://pypi.org/project/odxtools/) reads them, and turns requests and answers into names and values.
- **CDD:** this is Vector’s own format. The free library [cantools](https://pypi.org/project/cantools/) reads CDD files. Its page mentions diagnostic data but not fault codes, so check this with a real file. If not, export the CDD to ODX with Vector’s CANdelaStudio.

If both files exist, ODX is the better choice, because it is an open standard.

## ECU update over UDS (F26)

This updates the ECU under test. Updating BA2 itself over USB is F16.

The usual sequence is: start the programming session, unlock the ECU, erase, send the file in blocks, check it, and restart the ECU. The proposal is to run it on the PC, on top of the diagnostics (F20). BA2 then needs nothing beyond F1 and F2.

**What we can reuse on Windows and Linux**

- [udsoncan](https://udsoncan.readthedocs.io/en/latest/udsoncan/client.html) for the UDS services, with can-isotp for the transport
- [bincopy](https://pypi.org/project/bincopy/) to read Intel HEX and S-Record files
- [odxtools](https://pypi.org/project/odxtools/) to read ODX and PDX diagnostic files. Its page doesn’t mention ODX flash containers

**Limits and risks**

- **Time:** on classic CAN at 500 kbit/s, 1 MB takes at least 35 to 40 s by estimate, without erasing. CAN FD is several times faster if the ECU supports it. If USB pauses make it too slow, the block transport can move into BA2.
- **Stopped update:** the ECU may stay in its bootloader. The Jenkins job must be able to start the update again, and must not test an ECU whose update failed.
- **Unlocking:** the key calculation often comes as a Windows DLL. A Linux station would then need another version of it.
- **Power:** some ECUs need a power cycle after an update, or to recover from a stopped one. Jenkins does this with its own controlled power supply, so BA2 isn’t involved.

**Needed to specify it:** the flash sequence and file format of the ECU, its diagnostic message IDs, and how it is unlocked.

## ECU variables and parameters (F27)

CANape does this with XCP, a protocol for reading and writing ECU memory over CAN. The ELF file gives the name, address and type of each variable. An A2L file, made from the ELF, adds units, scaling and limits.

It all runs on the PC, so BA2 needs nothing beyond F1 and F2. This comes from the projects’ web pages; nothing has been tried.

| Tool | What it does | Catch |
| --- | --- | --- |
| [pycangui](https://raw.githubusercontent.com/davhodg/pycangui/master/README.md) (proposed as the program with windows) | Reads variables and tunes parameters over XCP or its older version CCP, with plots. Can create the A2L from the ELF. Also decodes DBC and does UDS and flashing | Not yet tried on real CAN hardware under Linux, according to its page. Whether it works with BA2’s CAN FD driver package is not checked |
| [pyXCP](https://pypi.org/project/pyxcp/) (proposed for Jenkins) | XCP from Python scripts, through python-can. Handles recording and unlocking | Its page doesn’t mention CAN FD |
| [a2ltool](https://pypi.org/project/a2ltool) (proposed for Jenkins) | Creates the A2L from the ELF, and updates the addresses after each ECU build | Command line only |

**Limits**

- **The ECU must contain XCP.** Development software usually does (Bogdan, 2026-12-23). Series software often has it switched off or locked, so tests that use F27 must be skipped there, not fail. UDS can then read memory by address, if the ECU allows it, but that is slower.
- **The ELF must match the software in the ECU.** Otherwise the addresses are wrong, and writing would change the wrong memory. Tests must check the version first.
- **Changed parameters** are usually in RAM and are lost when the ECU restarts, unless they are flashed.

**Needed to specify it:** the XCP CAN IDs of each ECU, whether XCP uses classic CAN or CAN FD, and how it is unlocked. An A2L file should be available (Bogdan, 2026-12-23) and usually contains the first two. After each ECU build, a2ltool updates its addresses from the new ELF.

## DBC viewer and editor (F24)

Claude’s proposal is to reuse SavvyCAN, which the project already has a guide for. Bogdan hasn’t chosen yet. This comes from the projects’ web pages; none of the tools has been tried.

| Tool | For | Against |
| --- | --- | --- |
| [SavvyCAN](https://www.savvycan.com/docs/dbc_manager.html) (proposed) | Edits messages and signals, and shows live traffic in the same program. Supports CAN FD DBC files [since V213](https://github.com/collin80/SavvyCAN/releases) | [A problem is reported](https://github.com/collin80/SavvyCAN/issues/886) when the signal editor is reopened after a rename. Not checked whether it is fixed |
| [Cute DBC Editor](https://www.linuxlinks.com/cute-dbc-editor-view-edit-can-database/) | Linux and Windows. Shows signals on a bit grid and checks for overlaps before saving | A separate program, AGPL v3 licence |
| [can-viewer](https://github.com/reneherrero/can-viewer) | Open source viewer | Early version (0.2.5), and CAN FD isn’t mentioned |

## Next hardware (Rev C)

No major hardware change is planned for BA2. The exception is a revision to pass the European tests, if BA2 proves successful in use (Bogdan, 2026-12-23). These are the electromagnetic compatibility (EMC) and ESD tests. They must be kept in mind from now on, so that passing them stays possible.

**Already logged for that revision** in the [hardware issues](HW_ISSUES.md):

- No ESD protection on USB (HW-005), and a CAN protection circuit on J4 that disturbs CAN FD (HW-017)
- The isolation of J5 is bridged on the board (HW-002)
- Fast HyperRAM signals disturb CAN, so they probably also radiate (HW-016)

**What to do from now on**

- **Slow signal edges:** new firmware uses the slowest pin speed that works, as the HyperRAM does now. Faster edges need a reason and a test.
- **Recover without help:** after an ESD pulse, BA2 should restart USB and CAN by itself. Bus-off recovery (F2) and automatic restart (F12) are therefore also needed for the tests.
- **A test mode:** both CAN channels, USB and HyperRAM busy at the same time, with errors counted. The lab needs this, and our own rig tests can use it too.
- **Log every finding:** each problem with interference or ESD goes into the hardware issues, marked for the next revision.

**Voltage measurement in the next revision** (Bogdan, 2026-12-23), for the supervision (F29). The circuits are a proposal:

| Voltage | Circuit | Why |
| --- | --- | --- |
| 5 V from USB | Two resistors and a small capacitor to an MCU measuring input | A weak USB port or cable shows up here first |
| Isolated 5 V of J5 | A detector on the isolated side, with a “voltage good” signal through an optocoupler | This supply didn’t start on board #1 (HW-015) |
| 1.8 V of the USB chip | Direct to an MCU measuring input | It was missing on board #1 because of a soldering fault |

The firmware file uses none of the MCU pins PA0, PA4, PA6, PA7 and PC4, so they are candidates for the inputs. This must be checked in the datasheet and the schematic. The detector for J5 must not bridge the isolation gap.

**Protection parts in the next revision**

The next revision has places for all EMC and ESD parts, even if they are not fitted, to see whether they disturb the functions (Bogdan, 2026-12-23). The proposal for each place:

| Place | Part | When not fitted |
| --- | --- | --- |
| CAN J4 and J5 | ESD diode made for CAN FD, instead of today’s circuit (HW-017) | Left open |
| CAN J4 and J5 | Common-mode choke | Bridged with 0 Ω resistors |
| USB data lines | ESD diode with very low capacitance (HW-005) | Left open |
| USB data lines | Common-mode choke | Bridged with 0 Ω resistors |
| HyperRAM lines | Series resistors (HW-016) | 0 Ω fitted |
| 5 V input | Filter and surge protection | Bridged or left open |
| USB and CAN connector shields | Resistor and capacitor to ground | Left open |

The parts must sit directly on the signal line, next to the connector, without side branches. Otherwise the empty places alone can disturb fast signals.

**How to test:** build one board without the parts and one with them, and run the same Jenkins tests on both, including CAN FD at 5 Mbit/s after pauses and the USB stress test. The second board is needed, because on Rev B it was the fitted part itself (C43) that disturbed CAN.

**Not optional:** the isolation gap of J5 (HW-002) and the ground layers can’t be added later. They must be right in the layout from the start.

Which standards apply should be agreed with a test lab before the layout starts. A short pre-test with a Rev B board would show the biggest problems early.

**New functions in the next revision** (Bogdan, 2026-12-23). What to include is decided, the circuits are a proposal:

| Feature | Circuit | Limits |
| --- | --- | --- |
| Switched termination (F46) | 120 Ω per channel, switched on and off, off after reset, with its real state read back. On J5, the spare isolated signal of the ADM3055E can control the switch | The switch must not disturb CAN FD at 5 Mbit/s. On J5 it must not bridge the isolation |
| Digital inputs | 2 inputs for 12 V signals, protected, with the 1 µs time stamp | Up to about 32 V |
| Digital outputs | 2 outputs that switch to ground, protected, off after reset | Small loads only, not the ECU’s supply |
| Analog inputs | 2 inputs for 0 to 18 V, with a divider and protection | The MCU has suitable pins free |
| Analog output | 1 output, for example to simulate a sensor | PA4 is a candidate. More than 3.3 V needs an amplifier |
| LIN (F48) | 1 channel with a LIN transceiver on a free serial port, and a switched 1 kΩ pull-up for the master role | Needs 12 V from the ECU’s supply. LDF files describe the LIN network, as DBC files do for CAN |

The numbers of inputs and outputs follow the size of the Vector VN1630A and are a first guess. The free MCU pins must be checked in the datasheet. These functions make the revision larger than the EMC and ESD changes alone, and every new connector also needs protection and testing.

The rest of this section is ideas, not a plan.

Bogdan asked for a relay on the next board (2026-12-23). The [earlier hardware checklist](BusAnalyzerII_RevB_Hardware_Modification_Checklist.md) already planned relays, but Rev B doesn’t have them. Which ones to build is a proposal; Bogdan is still deciding.

| Relay | What it is for | Proposal |
| --- | --- | --- |
| Ignition or wake-up input of the ECU | Wakes the ECU in exact time with the CAN messages, for example for sleep and wake-up tests (F18) | Yes, one small isolated relay contact on a connector |
| 120 Ω termination, one per channel | BA2 fits a bus that already has its terminators, without soldering (HW-010) | Yes, off after reset |
| Connection between J4 and J5 | The rig switches by itself between one shared bus and two separate ones, which the gateway tests need (F23) | Yes, if the contacts prove good enough for 5 Mbit/s. Closing it bridges the isolation of J5 |
| ECU main supply | Turns the whole ECU on and off | No. The current is too high for this board, and the power supply controlled by Jenkins does it |

**Automotive Ethernet:** only an idea for now (Bogdan, 2026-12-23).

**Hardware limit:** the ECUs usually need 1, 5 or 10 Gbit/s (Bogdan, 2026-12-23). BA2’s design can’t reach any of these.

| Speed | Hardware it takes |
| --- | --- |
| 100 Mbit/s | Today’s MCU, [100 Mbit/s at most](https://www.st.com/en/microcontrollers-microprocessors/stm32h735zg.html) |
| 1 Gbit/s | Another MCU, for example an [STM32N6](https://st.com/en/microcontrollers-microprocessors/stm32n647z0.html) with 1 Gbit/s Ethernet and three CAN FD channels. It comes only in BGA packages, so the board and much of the firmware would be new. USB 2.0 (480 Mbit/s) can’t pass a full 1 Gbit/s to the PC |
| 5 and 10 Gbit/s | No microcontroller board. It takes an FPGA or a network processor, 10 Gbit/s memory and board design, and a 10 Gbit/s link to the PC |

If a test needs Ethernet before that, a ready-made converter connects the ECU to a fast network card in the Jenkins PC, for example [this one for 2.5, 5 and 10 Gbit/s](https://www.machsystems.cz/en/products/embedded-networking/gateways-and-bus-converters/10gbase-t1-media-converter). Python tests then use Ethernet and BA2’s CAN together. For a common time, BA2 and the PC need a shared clock, which belongs to time synchronization (F25).

## Comparison with similar products

USB interfaces for CAN FD, compared on 2026-12-23 from the makers’ pages. A dash means that the page doesn’t say. The BA2 column is the board as it works today.

|  | BA2 today | [Vector VN1630A](https://www.vector.com/en/product/vn1600/) | [PEAK PCAN-USB Pro FD](https://www.peak-system.com/products/hardware/external-pc-interfaces/pcan-usb-pro-fd/) | [Kvaser USBcan Pro 2xHS v2](https://www.kvaser.com/product/kvaser-usbcan-pro-2xhs-v2-cb/) | [Intrepid ValueCAN 4-2](https://guide.intrepidcs.com/brochures/icsusa/ValueCAN-4-2.pdf) | [Waveshare USB-CAN-FD](https://www.waveshare.com/product/raspberry-pi/usb-can-fd.htm) |
| --- | --- | --- | --- | --- | --- | --- |
| Channels | 2 CAN FD | 2 CAN FD, up to 2 more CAN FD, LIN or others | 2 CAN FD, 2 LIN | 2 CAN FD | 2 CAN FD | 2 CAN FD |
| Fastest data rate | 5 Mbit/s | 8 Mbit/s | 12 Mbit/s | 8 Mbit/s | 8 Mbit/s | 5 Mbit/s |
| Sends frames | No | Yes | Yes | Yes | Yes | Yes |
| Time stamp to the PC | None from BA2 | 1 µs in one device | 1 µs | 1 µs | 25 ns | — |
| Error frames on purpose | No | Yes | Yes | Yes | Yes | — |
| Isolation | Not effective on Rev B | — | Each channel | Yes | From the PC | Each channel |
| Termination | Fixed | — | Solder jumpers | — | By software | By switch |
| Runs scripts in the device | No | — | — | Yes | Yes | — |
| Several devices in time | No | About 1 µs with a cable | — | Automatic on one PC | — | — |
| Digital and analog inputs and outputs | No | Yes | — | — | — | — |
| Windows and Linux | Linux only | Windows | Both | Both | Both | Windows; one version also Linux |

**Already on our list:** sending (F1), Windows (F14), time stamps (F10), error frames (F9, F22).

**Missing from our list:**

| Gap | Who has it | Rev B |
| --- | --- | --- |
| Bus load shown on the PC | PEAK | Possible in software. Now on the list as F49 |
| CAN FD at 8 Mbit/s | Vector, PEAK, Kvaser, Intrepid | J5 probably, J4 not guaranteed. Now on the list as F50 |
| Exact common time for several devices | Vector, Kvaser | Looks feasible over USB. Now on the list as F51 |
| Scripts that run in the device without the PC | Kvaser, Intrepid | Possible, but a lot of work. Our tests run in Python on the PC |
| Standard programming interface (J2534) for other tools | Intrepid | Possible, PC software for Windows |
| Termination switched by software | Intrepid | Needs new hardware. Now on the list as F46 |
| Digital and analog inputs and outputs | Vector | Needs new hardware for 12 V signals. Now on the list as F47 |
| LIN | Vector, PEAK | Needs new hardware. Now on the list as F48 |
| CAN XL | [Vector VN1640A](https://www.vector.com/en/product/vn1600/) | Not possible with this MCU |
| Housing, CE mark, stated temperature range | Most of them | Part of the product step (European tests) |

**What BA2 would add:** BLF playback timed from 16 MB of its own memory (F5), a gateway inside the device (F23), and firmware that can be changed freely. The first two aren’t built yet. They aren’t mentioned on the pages above, which doesn’t prove that the products lack them.

## Feasibility of F49 to F51

Checked on 2026-12-23 in the datasheets, the MCU reference manual and the firmware. Nothing was tried on the board.

**Bus load (F49): feasible, software only.** The length of each frame on the bus follows from its content and the bit rates, including the extra stuff bits. The PC tools can add up these times for each second.

- **Limit:** destroyed frames and frames that BA2 lost are missing from the sum, until BA2 reports them (F8, F9).
- **How to check:** compare with the CAN generator at a known load.

**CAN FD at 8 Mbit/s (F50): J5 probably yes, J4 not guaranteed.**

| Part | 8 Mbit/s |
| --- | --- |
| CAN controller in the MCU | Yes. The reference manual gives 8 Mbit/s as the highest data rate, and the 80 MHz clock used today divides evenly |
| J5, ADM3055E | Yes. The datasheet gives timing values for 8 and 12 Mbit/s |
| J4, TJA1044GT/3 | Not guaranteed. The [datasheet](https://static.chipdip.ru/lib/550/DOC030550088.pdf) guarantees up to 5 Mbit/s. The next board needs a transceiver made for 8 Mbit/s |
| The board | Unknown. The HyperRAM signals already disturbed reception at 5 Mbit/s (HW-016), and 8 Mbit/s leaves less margin |

- **How to check:** J5 needs a partner that can do 8 Mbit/s. The transceivers of the CAN generator must be checked first.

**Priority: low.** The ECUs use 1 Mbit/s with a data rate of 2 Mbit/s today (Bogdan, 2026-12-23). So 8 Mbit/s waits for the next board, and tests with 1M/2M come first.

**Common time for several BA2s (F51): looks feasible without a cable.** The PC sends a short timing signal to all USB devices, 8,000 times per second at BA2’s speed. Each BA2 notes its own clock when the signal arrives, and the PC calculates the difference between the clocks. [Kvaser MagiSync](https://kvaser.com/magisync/) works this way and states better than 0.5 µs.

- **Expected for BA2:** about 1 to 2 µs, because its clock counts in steps of 1 µs. This is an estimate.
- **Hardware:** the MCU connects this USB signal to two of its timers, so no board change is needed. An [ST forum user](https://community.st.com/t5/stm32-mcus-products/stm32h730-timer-capture-triggered-by-usb-sof-not-working/m-p/685444) couldn’t capture the time this way on a similar MCU. If it fails on BA2 too, an interrupt can read the clock, less exactly.
- **Condition:** all BA2s must be connected to the same USB hub, or to hubs behind the same root hub of the PC.
- **How to check:** two BA2s on the same CAN bus must give the same frame the same time. This needs a second board.
- **Before selling BA2:** check for patents on synchronization over USB. The search showed some US patents on this subject; they haven’t been read.

## Out of scope

- Switching the ECU’s main power, on any board, and its ignition input on Rev B. Stations usually have a power supply controlled by Jenkins (Bogdan, 2026-12-23). BA2 must keep running when the ECU loses power, and pick up the traffic again when it comes back (F2)

## What works today

- Receiving classic CAN and CAN FD up to 1M/5M on J4 and J5 in Linux, through SocketCAN
- A 6 MiB buffer, about 6 s at full load, for when the PC is busy
- Trigger recording before and after a bus error or a chosen ID; its PC tool runs only on Linux
- Jenkins builds, flashes the board and runs the CAN reception tests

## Open questions

- [ ] What are the ECU’s flash sequence and file format, and how is it unlocked? F26 needs them.
- [ ] Which relays should Rev C have? Bogdan is thinking about it.
- [ ] Can some of the existing CAPL scripts be shared, to count the functions they use? F42 needs it.

F18 and F21 are still to be defined.

Sources: [BLF reader in python-can](https://github.com/hardbyte/python-can/blob/main/can/io/blf.py), [its player](https://github.com/hardbyte/python-can/blob/main/can/player.py), [its gs\_usb driver](https://github.com/hardbyte/python-can/blob/main/can/interfaces/gs_usb.py), [BA2 hardware issues](HW_ISSUES.md)

Transceivers: [NXP TJA1044](https://www.nxp.com/products/interfaces/can-transceivers/can-with-flexible-data-rate/high-speed-can-transceiver-with-standby-mode-mantis-family:TJA1044), [ADM3055E datasheet](https://github.com/bogdan-tirzioru/BusAnalizerII/blob/master/AN/adm3055e-adm3057e.pdf), [BA2 pin audit](PIN_AUDIT.md)

PC tools: [cantools](https://github.com/cantools/cantools), [cangw](https://github.com/linux-can/can-utils/blob/master/cangw.c), [Linux CAN options with ISO-TP and gateway](https://github.com/torvalds/linux/blob/master/net/can/Kconfig)

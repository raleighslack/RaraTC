# RSync Firmware  
The goal of this project is to create a system of devices that are able to wirelessly sync to each other and output SMPTE LTC Timecode to make editing effortless.

![image info](./images/rsyncv1.jpg)

## How to Use Example

### Hardware Required

The custom RSYNC board created by Raleigh Slack.  

### Syncing boxes

One box is the **master**, the others are **followers** (the default). Boxes sync when they have the same group number. Use the RaraTC app to:

1. Connect to a box, make it the master, choose the frame rate and press "Set time from phone".
2. Leave the other boxes as followers in the same group. They lock within a few seconds and take over the time and frame rate.

If the master goes out of reach, the followers carry on at the rate they learned from it. Hold the button for five seconds and release it to switch a box off, press it to switch it on.

### How it works

- The master broadcasts a beacon twice a second over ESP-NOW, on Wi-Fi channel 6. Each beacon says exactly when the previous one was sent. Followers fit a line through the last beacons (`clock_sync.c`) to learn the offset and speed of the master's clock, and now and then measure the fixed radio latency with a request and response.
- The RMT peripheral generates the LTC signal (`ltc_output.c`). Each frame is made up to 0.5% longer or shorter to stay on the shared time (`smpte_timecode.c`).
- BLE is only for the app (`communication.h` describes the service). There is no pairing: any phone or ESP-NOW device in range can change the time and settings.

### Testing

`test/run.sh` tests the timing code on a PC, including simulated boxes with bad crystals and a busy radio. To measure real boxes, record box A on the left and box B on the right channel of one recorder, and run:

`python3 tools/ltc_compare.py recording.wav`

It also reads CSV from a logic analyser. The serial monitor prints the sync state every five seconds.

### References used

[LTC Timecode Standard](https://law.resource.org/pub/in/bis/S04/is.12429.1.1988.pdf) - Describes the way in which LTC Timecode functions and gives specifications as how to meet the SMPTE standard.  
[USB-C in Embedded Designs: Practical Overview](https://fraimichael.medium.com/usb-c-in-embedded-designs-practical-overview-17bed72da05a) - A very good overview on how to incoporate USB-C into even the smallest designs.  
[ESP32-C3 Docs](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32c3/index.html) - Gives a great overview on how to use FreeRTOS, as well as ESP32 specific libraries.  

### Tools Used

[Altium Designer](https://www.altium.com/altium-designer) - Main PCB design software  
[EasyEDA](https://easyeda.com/) - Can generate footprints and symbols for Altium

### Build and Flash

Run `idf.py -p PORT flash monitor` to build, flash and monitor the project.

**Flash encryption is on in `sdkconfig`.** The first start of a new board encrypts its flash for good. From then on, flash that board with `idf.py -p PORT encrypted-flash monitor`: a plain `flash` leaves it unable to start until you do. `idf.py -p PORT efuse-summary` shows whether a board is encrypted (`SPI_BOOT_CRYPT_CNT` is not 0).

For a board that isn't encrypted and should stay that way, use the test build. It has its own folder, `build-test`, and leaves `sdkconfig` alone:

`idf.py "@test_board.args" -p PORT flash monitor`

Works with ESP-IDF 5.4, 6.0 and 6.1.

(To exit the serial monitor, type ``Ctrl-]``.)

See the [Getting Started Guide](https://docs.espressif.com/projects/esp-idf/en/latest/get-started/index.html) for full steps to configure and use ESP-IDF to build projects.

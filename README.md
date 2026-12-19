# BCG Shell OTA firmware

Firmware shipped on the device (XIAO ESP32-C6 main board) before the data
server exists. It:

1. **Samples the sensor boards from power-on**: two ports, two daisy-chained
   boards each, 256 Hz, and streams the data live to the **BCG Viewer**
   over USB and over Wi-Fi. Nothing is recorded on the device yet.
2. **Joins Wi-Fi**, or opens a setup network where a phone can enter one
   at http://192.168.4.1.
3. **Updates itself over the air** from the latest GitHub release, with
   automatic rollback if a new firmware misbehaves.

## Wi-Fi setup (what the person in Kansas does)

On boot the device tries the saved network. If none is saved, or it fails
5 times in a row, it opens a setup network:

- Network: **`BCG-Setup-XXXX`** (XXXX = last 4 hex digits of the device's
  MAC address; the device ID is `BCG-XXXX`)
- Password: **`BCGsetup123`**

Join it from a phone, then open **http://192.168.4.1** in the browser
(type the `http://`; if the phone says the network has no internet, choose
to stay connected). Enter the home Wi-Fi name and password and press
*Save and connect*: the device saves them and **restarts**, then connects.
If the details were wrong, the setup network comes back after the failed
attempts.

If Wi-Fi is saved but the router is down, the device sits in setup mode;
after 5 minutes with no phone connected it restarts and tries the saved
network again. Only 2.4 GHz networks work (ESP32-C6).

## Data stream

| Where | What |
|-------|------|
| USB serial (115200, ttyACM / COM / cu.usbmodem) | one line per sample, plus log messages |
| TCP port **3333** | the same sample lines, to up to 3 viewers |
| UDP broadcast port **3334**, every 2 s, while on Wi-Fi | `BCGBEACON,<id>,<fw>,<ip>,3333` so the viewer finds the device |

```
S,<seq>,<t_us>,<chain1 hex64>,<chain2 hex64>     every sample (256 Hz)
I,<device id>,<firmware>,<ip or ->,<setup|online|offline>   every 5 s
```

Each chain is 4 × 16-bit words, MSB first: W0/W1 = board 1 DC/AC,
W2/W3 = board 2 DC/AC. Pins and timing are the same as the verified
`bcg_sensor_test` firmware (CONVST GPIO0, DATA1 GPIO1, CLK1 GPIO21,
DATA2 GPIO2, CLK2 GPIO22). Sampling runs at high priority and never waits
for USB or Wi-Fi: if an output can't keep up, lines are dropped for that
output only.

## Over-the-air updates

10 s after Wi-Fi connects, then every 6 h (15 min after a failure), the
device reads the header of

    https://github.com/<BCG_OTA_GITHUB_REPO>/releases/latest/download/bcg_firmware.bin

and installs it if its version differs from the running one and was not
rolled back before on this device. The repo is set in
`components/bcg_config/include/bcg_config.h` and **must be public**.

A newly installed firmware that crashes, reboots, or cannot reach the
update server within 15 minutes is rolled back to the previous one.

### Releasing a new firmware

Every firmware released to these devices must:

1. use this `partitions.csv` and the settings in `sdkconfig.defaults`
   (the partition table cannot change over the air);
2. include `components/bcg_ota` and call `bcg_ota_init()` and
   `bcg_ota_start()`, otherwise it is rolled back and can never update again;
3. be built with the same ESP-IDF (v6.0.1);
4. have a new version in `version.txt`, same as the release tag.

```sh
echo v1.0.1 > version.txt
idf.py build
cp build/shell_ota.bin bcg_firmware.bin       # asset name must be exactly this
gh release create v1.0.1 bcg_firmware.bin --repo <owner>/<repo> --title v1.0.1
```

Devices install the release marked **Latest** the next time they boot, or
within 6 hours.

## Building and flashing (USB)

```sh
. ~/.espressif/tools/activate_idf_v6.0.1.sh
idf.py build
idf.py -p /dev/ttyACM0 flash            # keeps saved Wi-Fi
idf.py -p /dev/ttyACM0 erase-flash flash  # factory fresh: clears saved Wi-Fi too
```

## Layout

| Component | Job |
|-----------|-----|
| `bcg_stream` | sensor sampling, USB/TCP stream, discovery beacon |
| `bcg_wifi` | station + setup access point, saved credentials (NVS) |
| `bcg_provisioning` | setup web page at http://192.168.4.1, restart after save |
| `bcg_ota` | GitHub release check, install, rollback |
| `bcg_config` | all settings, device ID from MAC |

Flash layout (4 MB): nvs 24 KB @0x9000, otadata 8 KB @0xf000,
phy_init 4 KB @0x11000, ota_0 1984 KB @0x20000, ota_1 1984 KB @0x210000.

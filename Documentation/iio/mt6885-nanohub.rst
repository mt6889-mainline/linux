.. SPDX-License-Identifier: GPL-2.0-only

MT6885 NanoHub on OPPO CPH2201
==============================

The driver starts the Sensor Co-Processor (SCP) from an image that the
CPH2201 bootloader stages in reserved memory. The firmware controls the
sensor buses. The IIO device named **mt6885-nanohub** requests a sample
on demand and then disables that stream. It caches a sample for 100 ms
so sequential X, Y and Z reads can share one conversion.

Reading the sensors
-------------------

Locate the device by the contents of ``/sys/bus/iio/devices/iio:device*/name``.
On the CPH2201 tested, the channel labels identify a BMI160 accelerometer
and gyroscope, an AKM09918 magnetometer and a TCS3701 light sensor. The
firmware supplies the names, so another production run may differ.

* Multiply ``in_accel_{x,y,z}_raw`` by ``in_accel_scale`` for m/s².
  Each count represents 0.001 m/s².
* Multiply ``in_anglvel_{x,y,z}_raw`` by ``in_anglvel_scale`` for rad/s.
  Each count represents 0.000001 rad/s.
* Multiply ``in_magn_{x,y,z}_raw`` by ``in_magn_scale`` for gauss.
  Each count represents 0.0001 gauss (0.01 µT). Computing a compass
  heading requires calibration for local magnetic interference and tilt
  compensation.
* ``in_illuminance_raw`` is the first word of the TCS3701 RGBW report.
  Its response can depend on display brightness. Conversion to lux needs
  the panel and sensor calibration used by the Android light fusion code.

The hub reports LIGHT as its physical sensor name source and accepts the
light calibration through that ID. The CPH2201 firmware produces data on
its separate RGBW stream. A failed read or a stale timestamp is an error,
including when a firmware query returns an empty record.

Optional factory calibration
----------------------------

A built-in driver can load the following file from the initramfs at probe
when firmware loading is enabled::

    /lib/firmware/mediatek/cph2201-nanohub-cal.bin

Use the 28-byte record from the same handset. Its fields are consecutive
little-endian words in the original factory units. These offsets refer to
the start of the CPH2201 v2 ``oplus_custom`` partition.

.. list-table:: Calibration record
   :header-rows: 1

   * - Record offset
     - Partition offset
     - Byte count
     - Data
   * - 0
     - 120
     - 4
     - Light gain
   * - 4
     - 160
     - 12
     - Static accelerometer X, Y and Z biases
   * - 16
     - 200
     - 12
     - Static gyro X, Y and Z biases

The driver sends the original gain and signed bias words to the SCP
without rescaling. The firmware interprets the factory values. The IIO
scales above apply to returned samples only. If the file is absent, the
hub uses its firmware defaults. Keep the extract local to the handset.
Other OPPO models and calibration layouts can use different offsets.

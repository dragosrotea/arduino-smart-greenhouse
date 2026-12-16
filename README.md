# Smart Greenhouse

An Arduino Uno project that monitors a plant and controls watering and ventilation. Built as a small shoebox greenhouse with local displays, three buttons and sound alerts.

## Features

- Automatic irrigation using filtered soil readings, short pump pulses and absorption pauses.
- Temperature- and humidity-controlled ventilation with three PWM levels and hysteresis.
- Float-switch reservoir monitoring, watering attempt limits and pump runtime limits.
- Manual watering, automatic irrigation pause/resume and adjustable thresholds.
- LCD status display and a TM1637 display showing the filtered soil raw value.
- Ultrasonic door-opening alert and an optional buzzer melody.

## Hardware and wiring

| Component | Arduino connection |
|---|---|
| Capacitive soil sensor | AO/AOUT → A0 |
| Float switch | D2 and GND; `INPUT_PULLUP` |
| HC-SR04 ultrasonic sensor | TRIG → D4, ECHO → D5 |
| Active alert buzzer | D6 through series resistor; negative → GND |
| DHT11 module | Signal → D7 |
| L9110 fan module | INB → D8, INA → D9 |
| Pump driver: 2N2222A | D10 → base resistor → base |
| Passive melody buzzer | D11 through series resistor; negative → GND |
| TM1637 four-digit display | CLK → D12, DIO → D13 |
| Button B1 | A1 and GND |
| Button B2 | A2 and GND |
| Button B3 | A3 and GND |
| LCD 1602 with I2C backpack | SDA → A4, SCL → A5; address `0x27` |

The sensors and displays use their appropriate 5 V and GND connections. Buttons use internal pull-ups, so a press reads LOW. The tested float reads LOW when lowered/closed and HIGH when raised/open; HIGH is configured as water available.

The pump uses a transistor switch: emitter → GND, collector → pump negative, pump positive → regulated 5 V motor supply. A flyback diode sits across the pump, with its striped cathode at pump positive. Verify the transistor's actual pinout before wiring. The base resistor limits Arduino output current; the diode suppresses the motor's switch-off voltage spike. The L9110 module already contains the fan's driver.

The motor supply must handle startup current. If separate supplies are used, connect their grounds and keep the external motor +5 V separate from the Arduino USB +5 V rail. The transistor switches current; it does not increase the supply's capacity.

## Setup

1. Open `SmartGreenhouse/SmartGreenhouse.ino` in Arduino IDE.
2. Install **LiquidCrystal_I2C**, **DHT sensor library by Adafruit** (and its Adafruit Unified Sensor dependency), and **TM1637 by Avishay Orpaz**. `Wire` comes with the board core.
3. Select **Arduino Uno**, choose the port and upload. Use a current Arduino AVR Boards core supporting `Wire.setWireTimeout()`.
4. Open Serial Monitor at **9600 baud**. Automatic irrigation starts paused.
5. Check readings and the float orientation before enabling irrigation. Keep the pump submerged, exposed electronics dry and the outlet directed into a cup for initial tests.

## Controls

A short press is detected on release; a long hold takes 1.2 seconds. Buttons are polled with 30 ms software debounce.

| Button | Short press in normal mode | Long hold in normal mode |
|---|---|---|
| B1 | Toggle automatic irrigation; cancel an active cycle and pause | Enter/exit settings while idle |
| B2 | Request one watering pulse | Clear an eligible fault |
| B3 | Toggle melody | No action |

In settings, B1 advances through **soil start → soil stop → fan temperature → fan humidity → exit**. B2 increases and B3 decreases the selected value. Changes reset on restart.

Serial commands: `p` watering, `a` auto/pause, `r` reset fault, `f` three-second fan test, `b` alert beep, `m` melody toggle.

## Operating logic

| Setting | Default |
|---|---|
| Soil start / stop | 450 / 400 raw ADC units; higher means drier in the tested setup |
| Dry confirmation | 10 seconds |
| Pump pulse / soaking pause | 3 seconds / 60 seconds |
| Automatic attempts / cooldown | Up to 3 pulses / 5 minutes after a cycle |
| Pump runtime allowance | 30 seconds per fixed one-hour uptime window, including manual watering |
| Fan starts | Temperature ≥ 28 °C or humidity ≥ 75% |
| Fan stops | Temperature ≤ 26 °C and humidity ≤ 70% |

Soil updates average ten readings, then apply smoothing. Automatic watering uses `IDLE`, `WATERING` and `SOAKING` states. Manual watering makes one pulse followed by the soaking pause; requests during a cycle are blocked. The stop threshold is checked after soaking, not used to cut a pulse short. Low water or an invalid soil signal stops an active cycle.

Ventilation uses PWM 200, 230 or 255 as conditions rise, with a 500 ms full-speed starting boost. A failed DHT read commands full ventilation. Most timing uses `millis()` so controls remain responsive; DHT and sonar reads are skipped while pumping.

The door alert beeps once after three consecutive valid distances above 20 cm. Closing within 15 cm re-arms it. No echo is not treated as an open door.

The LCD shows temperature, humidity and state: `PAUSE` pauses automatic irrigation only; `F:0`/`F:1` means commanded fan off/on. TM1637 shows the filtered soil raw reading, not a moisture percentage.

| Fault code | Meaning |
|---|---|
| 0 | No fault |
| 1 | Soil signal near an ADC limit |
| 2 | Soil stop target unmet after maximum automatic attempts |
| 3 | Water lost during watering or soaking |
| 4 | Pump runtime allowance exceeded |

Correct the cause, then hold B2 or send `r` to clear an eligible fault. Automatic irrigation remains paused until enabled again.

## Testing and limitations

The LCD, DHT11, soil sensor, buttons, float, pump, fan and buzzers were checked individually before integration. Observed soil readings were approximately **584–597 in air** and **359–372 in slightly moist soil**.

For a demo, verify sensor readings, request one manual pulse, check low-water protection, run `f`, open/close the door and try the settings and melody. Allow the 60-second soaking period before another watering request.

Soil thresholds are provisional raw values, not a calibrated moisture percentage. Pump delivery volume and supply-current margin need measurement. Settings and runtime accounting are not persistent. Displays report commanded operation, not measured water flow or fan rotation. An unplugged float wire also reads HIGH with this wiring, so disconnection cannot be distinguished from water available.

**Author:** Rotea Dragoș

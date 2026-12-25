# Low-speed circulation between heating cycles

When heating is satisfied and the compressor has stopped, the ESP32 switches the unit to Fan Only + Low. It returns to Heat + Auto when heat is needed. It builds on the [Follow Me temperature backup](../fallback/README.md).

> **A dead ESP32 cannot restore heating.** Fan Only turns the unit's own heating off, and power cycling the unit restores Fan Only. Keep circulation off when nobody is home, and set up the alerts.

## Behaviour

Circulation starts after all of these hold for the idle delay (10 minutes): Heat with fan on Auto, HA control temperature above the setpoint, outdoor unit under 100 W, heat strips under 10 W, someone home, no defrost or fault, and the unit answering.

It returns to Heat + Auto when the control temperature is at or below the setpoint, HA data is over 2 minutes old, nobody is home, the unit reports a fault, or you turn it off. The change is repeated until the unit confirms Heat. `Heating Restore Failed` turns on after about a minute without confirmation. After a restart the ESP32 restores Heat only if it had started the circulation itself.

Manual changes always win:

| You change | Result |
|---|---|
| Setpoint | Used at once. Circulation continues only if the house is still above it |
| Heat | Heat + Auto. The idle delay starts again |
| Fan speed while circulating | Heat with that speed. No circulation until the fan is back on Auto |
| Fan Only | Stays in Fan Only, **without heating**, until you change it |
| Off, Cool, Dry or Heat/Cool | Stays there, also after a restart |
| `Resume Heating and Circulation` button | Heat + Auto from any of the above |

A change made on another controller, such as a remote, is respected once the unit has reported it for 10 seconds. Two limits: Fan Only selected there during circulation looks the same as automatic circulation, and a fan speed changed there is not detected.

While circulating, the thermostat shows Fan Only. `Requested Mode` stays on Heat, and `Heating Target` always adjusts the heating setpoint. Setpoints are whole degrees, because the unit drops fractions.

## Setup

1. Set up and test the fallback package first.
2. Copy `circulation.h` and `circulation.yaml` beside your node YAML and add the package. If your climate ID is not `heatpump`, override `climate_id` under `substitutions`.

   ```yaml
   packages:
     backup: !include backup.yaml
     circulation: !include circulation.yaml

   # Merge into the existing midea_xye climate entry.
   climate:
     - platform: midea_xye
       id: heatpump
       supported_modes: [HEAT, COOL, DRY, FAN_ONLY]  # HEAT and FAN_ONLY are required
   ```

3. After flashing, check the entity IDs in `home-assistant.yaml` and load it as a Home Assistant package.
4. Leave `Automatic Circulation` off for 48 hours. `Circulation Ready` shows when it would circulate, and `Circulation Status` shows why not.
5. Turn it on while you are there. Check the unit's setpoint, `Actual Mode`, blower power, and every row of the table above.
6. Also test an HA outage and an ESP32 restart while circulating. Confirm that `Actual Mode` returns to `HEAT` each time.

To stop, turn `Automatic Circulation` off and wait for `Actual Mode` to show `HEAT` before you flash or remove the package.

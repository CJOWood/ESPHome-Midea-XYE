# Follow Me temperature backup

The ESP32 supplies room temperature only. It never writes a setpoint, changes mode or runs a schedule. If the unit is off it stays off. A missed HA setback will leave the prior target in effect.

## Integration

1. Back up the existing node YAML. Copy `backup.yaml` beside it. Use `node.yaml` only as a build fixture. Keep the existing encrypted API, OTA, Wi-Fi credentials, UART, one-wire bus, climate configuration and external component source.
2. Add the package and climate options shown below. Remove the previous HA import named `follow_me`, its throttle/debounce filters and the old direct API action that could bypass the selector. Replace the existing Dallas entry with the package entry. Preserve its original address under `platform: dallas_temp` in the package to bind the same probe. The fixture assumes one device on the bus.
3. Load `home-assistant.yaml` as a Home Assistant package under `homeassistant.packages`. Check the two temperature entity IDs and the ESPHome action name against your installation. The house aggregate must list its rooms in the `entity_id` attribute, as the "Combine the state of several sensors" and group helpers do (see [Changing a room's sensor](#changing-a-rooms-sensor)). Validate both configurations before deployment. After flashing, verify the new action appears in HA and restart HA to load its package.
4. Check `Temperature Fallback Active` and `Effective Control Temperature` before leaving the system unattended. The offset defaults to −1°C and persists on the ESP32. The package disables the API and built-in Wi-Fi reboot timers. Instead, the ESP32 restarts after 6 hours without Wi-Fi, also when a fallback hotspot is configured. Follow Me pauses until the probe reports again after the restart.

```yaml
packages:
  backup: !include backup.yaml

# Merge into the existing midea_xye climate entry.
climate:
  - platform: midea_xye
    follow_me_sensor: follow_me
    follow_me_interval: 30s
    current_temperature_from_unit: true
```

## Changing a room's sensor

The package names only the house aggregate, never a room sensor. To keep every entity ID fixed when hardware changes, put one helper between each sensor and the aggregate:

1. For each room, create a **Group > Sensor group** helper of type **First available** that holds the room's sensor.
2. Make those helpers the members of the house aggregate, and use them on dashboards.

To change a sensor, enable its "Last seen" entity, then pick it in the room's helper and remove the old one. Keep one sensor per helper. The report age follows the sensor in the helper, and the new choice applies within 10 seconds. The `rooms` attribute of `Room sensor report age` shows which sensor each room uses and when it last reported.

## Behaviour and checks

- HA sends the control temperature every 30 seconds. At least two rooms must have reported within 45 minutes and after the first two minutes of HA startup. Enable the "Last seen" entity of each Zigbee2MQTT room sensor, or a steady temperature counts as a missing report. HA report timestamps cannot prove the original sample time if a gateway replays cached values.
- The ESP32 uses the HA value while it is less than 120 seconds old. Otherwise, and on boot, it uses the wired probe plus the offset. It returns to HA on the first valid report.
- Values outside 10–35°C are ignored. If HA is missing and the probe has no valid sample for 150 seconds, Follow Me is suspended. Confirm the equipment's internal sensor takeover and delay on site.
- On the probe, the value sent is a whole degree. It changes only when the reading is at least 0.75°C away from it, which gives a 0.5°C dead band. There is no other smoothing.
- For supervised commissioning, disable only the heartbeat automation for three minutes. Check the fallback sensor, temperature, unit readback and unchanged target. Re-enable it and verify that HA takes over on the next report. Test sustained network loss and probe failure on a bench before relying on the fallback. To roll back, restore the previous firmware and remove the HA package.

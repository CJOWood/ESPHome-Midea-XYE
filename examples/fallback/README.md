# Follow Me temperature backup

The ESP32 supplies room temperature only. It never writes a setpoint, changes mode or runs a schedule. If the unit is off it stays off. A missed HA setback will leave the prior target in effect.

## Integration

1. Back up the existing node YAML. Copy `backup.yaml` and `follow_backup.h` beside it. Use `node.yaml` only as a build fixture. Keep the existing encrypted API, OTA, Wi-Fi credentials, UART, one-wire bus, climate configuration and external component source.
2. Add the package and climate options shown below. Remove the previous HA import named `follow_me`, its throttle/debounce filters and the old direct API action that could bypass the selector. Replace the existing Dallas entry with the package entry. Preserve its original address under `platform: dallas_temp` in the package to bind the same probe. The fixture assumes one device on the bus.
3. Load `home-assistant.yaml` as a Home Assistant package under `homeassistant.packages`. Check the two temperature entity IDs and the ESPHome action name against your installation. The house aggregate must expose its room sensors in the `entity_id` attribute. Validate both configurations before deployment. After flashing, verify the new action appears in HA and restart HA to load its package.
4. Check the source and effective temperature before leaving the system unattended. The offset defaults to −1°C and persists on the ESP32. The package disables the API and built-in Wi-Fi reboot timers. Instead, the ESP32 restarts after 6 hours without Wi-Fi, also when a fallback hotspot is configured. Follow Me pauses until the probe reports again after the restart. Change `wifi_restart_ms` in the package to adjust this.

```yaml
packages:
  backup: !include backup.yaml

# Merge into the existing midea_xye climate entry.
climate:
  - platform: midea_xye
    follow_me_sensor: follow_me
    follow_me_interval: 30s
    follow_me_max_age: 90s
    current_temperature_from_unit: true
```

## Behaviour and checks

- HA sends the rounded control value and precise house median every 30 seconds. At least two rooms must have reported within 45 minutes and after the first two minutes of HA startup. HA report timestamps cannot prove the original sample time if a gateway replays cached values.
- On boot or after 120 seconds without a valid heartbeat, the ESP32 uses the wired probe. Selection runs every five seconds. The corrected reading crosses a whole-degree rounding boundary by 0.2°C in either direction before switching. HA recovery requires two consecutive valid reports at least 20 seconds apart, or five if the median is more than 2°C from the corrected probe. The probe can delay HA but never block it. The control value must be within 1°C of the median.
- `Temperature Probe Mismatch` turns on while the probe and the median differ by more than 2°C. Check the probe and offset, because the fallback would use that reading.
- An invalid HA report or probe sample counts as missing. The last good value stays in use until its timeout.
- With no valid HA input, 150 seconds without a valid probe sample suspends Follow Me. Both raw inputs accept 10–35°C. The component also expires the selected input independently after 90 seconds without a refresh. Confirm the equipment's internal sensor takeover and delay on site.
- For supervised commissioning, disable only the heartbeat automation for three minutes. Check the source, temperature, unit readback and unchanged target. Re-enable it and verify recovery after two reports. Test sustained network loss and probe failure on a bench before relying on the fallback. To roll back, restore the previous firmware and remove the HA package.

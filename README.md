# ESPHome Midea XYE

Standalone ESPHome external component for Midea-compatible heat pumps over the XYE RS-485 bus.

Extracted from [mdrobnak/esphome](https://github.com/mdrobnak/esphome/tree/mdrobnak-0.3.0/esphome/components/midea_xye), tag `mdrobnak-0.3.0`, commit `b5bad14ee58f8c41e51b40b26810f53528ccfe9a`. This repository contains only that component, its documentation, and the original license. ESPHome supplies the core and standard dependencies during compilation.

## Installation

Replace your existing Midea external component source with:

```yaml
external_components:
  - source: github://CJOWood/ESPHome-Midea-XYE@fix/midea-climate-traits-compat
    components: [midea_xye]
```

Keep your existing UART, climate, sensors, switches, and `midea_ac.follow_me` configuration. For reproducible builds, replace the branch name with a tested commit SHA.

The compatibility branch registers custom presets and fan modes on `Climate` during setup instead of the removed `ClimateTraits` methods. No protocol or temperature-control changes are included.

See the [original component documentation](esphome/components/midea_xye/README.md) for configuration details.

## License and credits

The original [ESPHome license](LICENSE) is retained: C++ runtime code is GPLv3; Python and other code is MIT. Existing copyright notices and acknowledgments are preserved. Credit belongs to the original ESPHome, mdrobnak, and XYE component contributors listed in the component documentation.

if(CONFIG_ZMK_INPUT_PROCESSOR_ACCELERATION)
  zephyr_library_sources(src/input_processor_accel.c)
endif()
if(CONFIG_ZMK_INPUT_PROCESSOR_TAP_DRAG)
  zephyr_library_sources(src/input_processor_tap_drag.c)
endif()

# Reboot on fatal error, on the half that runs the trackpad processors.
if(CONFIG_ZMK_INPUT_PROCESSOR_TAP_DRAG AND CONFIG_REBOOT)
  zephyr_library_sources(src/fatal_reboot.c)
endif()

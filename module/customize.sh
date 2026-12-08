SKIPUNZIP=0

ui_print "- Installing ColorOS Spatializer Bridge v0.11 (Genuine OplusEffectSpatializer)"
ui_print "- Setting vendor library and /odm/etc/spatializer permissions..."

set_perm_recursive "$MODPATH/system/vendor/lib64" 0 0 0755 0644 u:object_r:vendor_file:s0
set_perm_recursive "$MODPATH/system/odm/etc/spatializer" 0 0 0755 0644 u:object_r:vendor_configs_file:s0
set_perm "$MODPATH/service.sh" 0 0 0755

ui_print "- Done! Reboot to activate. Disable or remove module to restore stock 100%."

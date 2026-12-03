idf_component_register(SRC_DIRS "." INCLUDE_DIRS "." REQUIRES framework-arduinoespressif32 ulp)
ulp_embed_binary(usb_watch "${CMAKE_CURRENT_LIST_DIR}/../lp/usb_watch.c" "main.cpp")

# miniz 3.0.2 inflater (tinfl) only, for reading EPUB (zip) entries. See miniz_export.h for why
# the symbols are renamed (the ESP32-S3 ROM has its own tinfl).
idf_component_register(SRCS "miniz_tinfl.c"
                       INCLUDE_DIRS "."
                       PRIV_INCLUDE_DIRS "shim")
# Vendored code: don't let its warnings fail the build.
target_compile_options(${COMPONENT_LIB} PRIVATE -w)

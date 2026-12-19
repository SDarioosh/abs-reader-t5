# Nayuki's QR Code generator library, C version (MIT; the licence is in the source headers),
# vendored unchanged from github.com/nayuki/QR-Code-generator at 9a217d4. Used by the phone
# setup screen (main/ui/ui_phone_setup.c) to show the setup page's address as a QR code.
idf_component_register(SRCS "qrcodegen.c" INCLUDE_DIRS ".")

# Changelog

## Request plain AHB usage before allocation

PanVK now adds `AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY` to default-compression
AHardwareBuffer color-attachment usage queries on MediaTek devices with Mali
architecture 12+ and Android API 33+. This passes the allocator hint before it
creates the buffer. The hint is limited to these queries and does not globally
filter AFBC modifiers.

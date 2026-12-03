/* Read-only ABI oracle, compiled with the target's installed UAPI headers. */
#include <linux/firewire-cdev.h>
#include <stddef.h>
#include <stdio.h>
#define ROW(n, i) printf("\"" #n "\":{\"size\":%zu,\"ioctl\":%lu},", sizeof(struct fw_cdev_##n), (unsigned long)(i))
#define OFF(n, f) printf("\"" #n "." #f "\":%zu,", offsetof(struct fw_cdev_##n, f))
int main(void) {
    printf("{\"pointer_bytes\":%zu,\"structs\":{", sizeof(void *));
    ROW(get_info, FW_CDEV_IOC_GET_INFO);
    ROW(send_request, FW_CDEV_IOC_SEND_REQUEST);
    ROW(create_iso_context, FW_CDEV_IOC_CREATE_ISO_CONTEXT);
    ROW(queue_iso, FW_CDEV_IOC_QUEUE_ISO);
    ROW(start_iso, FW_CDEV_IOC_START_ISO);
    ROW(stop_iso, FW_CDEV_IOC_STOP_ISO);
    ROW(allocate_iso_resource, FW_CDEV_IOC_ALLOCATE_ISO_RESOURCE);
    printf("\"event_bus_reset\":{\"size\":%zu}},\"offsets\":{", sizeof(struct fw_cdev_event_bus_reset));
    OFF(get_info, rom); OFF(get_info, bus_reset); OFF(get_info, card);
    OFF(send_request, offset); OFF(send_request, closure); OFF(send_request, data); OFF(send_request, generation);
    OFF(create_iso_context, closure); OFF(create_iso_context, handle);
    OFF(queue_iso, packets); OFF(queue_iso, data); OFF(queue_iso, size); OFF(queue_iso, handle);
    OFF(event_bus_reset, generation); OFF(event_response, data);
    OFF(event_iso_interrupt, header); OFF(event_iso_resource, channel);
    printf("\"event_iso_resource.bandwidth\":%zu}}\n", offsetof(struct fw_cdev_event_iso_resource, bandwidth));
    return 0;
}

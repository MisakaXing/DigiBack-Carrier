/* Target-header ABI oracle only. No camera or driver operations. */
#include <linux/firewire-cdev.h>
#include <stddef.h>
#include <stdio.h>
int main(void) {
    printf("{\"pointer_bytes\":%zu,\"sizes\":{\"get_info\":%zu,\"bus_reset\":%zu,\"send_request\":%zu,\"create_iso_context\":%zu,\"queue_iso\":%zu,\"start_iso\":%zu,\"stop_iso\":%zu,\"resource\":%zu},",
        sizeof(void*),sizeof(struct fw_cdev_get_info),sizeof(struct fw_cdev_event_bus_reset),sizeof(struct fw_cdev_send_request),sizeof(struct fw_cdev_create_iso_context),sizeof(struct fw_cdev_queue_iso),sizeof(struct fw_cdev_start_iso),sizeof(struct fw_cdev_stop_iso),sizeof(struct fw_cdev_allocate_iso_resource));
    printf("\"offsets\":{\"get_info.rom\":%zu,\"get_info.bus_reset\":%zu,\"get_info.card\":%zu,\"request.offset\":%zu,\"request.closure\":%zu,\"request.data\":%zu,\"request.generation\":%zu,\"context.closure\":%zu,\"context.handle\":%zu,\"queue.size\":%zu},",
        offsetof(struct fw_cdev_get_info,rom),offsetof(struct fw_cdev_get_info,bus_reset),offsetof(struct fw_cdev_get_info,card),offsetof(struct fw_cdev_send_request,offset),offsetof(struct fw_cdev_send_request,closure),offsetof(struct fw_cdev_send_request,data),offsetof(struct fw_cdev_send_request,generation),offsetof(struct fw_cdev_create_iso_context,closure),offsetof(struct fw_cdev_create_iso_context,handle),offsetof(struct fw_cdev_queue_iso,size));
    printf("\"ioctls\":{\"get_info\":%lu,\"send_request\":%lu,\"create_iso_context\":%lu,\"queue_iso\":%lu,\"start_iso\":%lu,\"stop_iso\":%lu,\"allocate_iso_resource\":%lu,\"deallocate_iso_resource\":%lu,\"get_speed\":%lu},",
        (unsigned long)FW_CDEV_IOC_GET_INFO,(unsigned long)FW_CDEV_IOC_SEND_REQUEST,(unsigned long)FW_CDEV_IOC_CREATE_ISO_CONTEXT,(unsigned long)FW_CDEV_IOC_QUEUE_ISO,(unsigned long)FW_CDEV_IOC_START_ISO,(unsigned long)FW_CDEV_IOC_STOP_ISO,(unsigned long)FW_CDEV_IOC_ALLOCATE_ISO_RESOURCE,(unsigned long)FW_CDEV_IOC_DEALLOCATE_ISO_RESOURCE,(unsigned long)FW_CDEV_IOC_GET_SPEED);
    printf("\"async\":{\"allocate_size\":%zu,\"response_size\":%zu,\"allocate_region_end\":%zu,\"response_data\":%zu,\"response_handle\":%zu,\"request2_data\":%zu,\"request2_source\":%zu,\"request2_destination\":%zu,\"request2_generation\":%zu,\"allocate_ioctl\":%lu,\"deallocate_ioctl\":%lu,\"response_ioctl\":%lu},",
        sizeof(struct fw_cdev_allocate),sizeof(struct fw_cdev_send_response),offsetof(struct fw_cdev_allocate,region_end),offsetof(struct fw_cdev_send_response,data),offsetof(struct fw_cdev_send_response,handle),offsetof(struct fw_cdev_event_request2,data),offsetof(struct fw_cdev_event_request2,source_node_id),offsetof(struct fw_cdev_event_request2,destination_node_id),offsetof(struct fw_cdev_event_request2,generation),
        (unsigned long)FW_CDEV_IOC_ALLOCATE,(unsigned long)FW_CDEV_IOC_DEALLOCATE,(unsigned long)FW_CDEV_IOC_SEND_RESPONSE);
    printf("\"mc\":{\"set_channels_size\":%zu,\"set_channels_handle\":%zu,\"event_size\":%zu,\"event_completed\":%zu,\"set_channels_ioctl\":%lu,\"event_type\":%u}}\n",
        sizeof(struct fw_cdev_set_iso_channels),offsetof(struct fw_cdev_set_iso_channels,handle),
        sizeof(struct fw_cdev_event_iso_interrupt_mc),offsetof(struct fw_cdev_event_iso_interrupt_mc,completed),
        (unsigned long)FW_CDEV_IOC_SET_ISO_CHANNELS,FW_CDEV_EVENT_ISO_INTERRUPT_MULTICHANNEL);
    return 0;
}

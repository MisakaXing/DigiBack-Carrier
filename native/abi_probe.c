/* Compile and run on the test board, using its own installed UAPI headers. */
#include <linux/firewire-cdev.h>
#include <stddef.h>
#include <stdio.h>
int main(void) {
    printf("{\"pointer_bytes\":%zu,\"get_info_size\":%zu,\"send_request_size\":%zu,"
           "\"iso_context_size\":%zu,\"queue_iso_size\":%zu,\"iso_header_offset\":%zu,"
           "\"response_data_offset\":%zu,\"ioctl_get_info\":%lu,\"ioctl_queue_iso\":%lu}\n",
           sizeof(void *), sizeof(struct fw_cdev_get_info),
           sizeof(struct fw_cdev_send_request), sizeof(struct fw_cdev_create_iso_context),
           sizeof(struct fw_cdev_queue_iso), offsetof(struct fw_cdev_event_iso_interrupt, header),
           offsetof(struct fw_cdev_event_response, data),
           (unsigned long)FW_CDEV_IOC_GET_INFO, (unsigned long)FW_CDEV_IOC_QUEUE_ISO);
    return 0;
}

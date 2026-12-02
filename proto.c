#include "proto.h"

int valid_record_size(uint16_t rs) {
    return rs == 256 || rs == 512 || rs == 1024;
}

uint32_t total_records(uint32_t file_size, uint16_t record_size) {
    if (file_size == 0 || record_size == 0) return 0;
    return (file_size + record_size - 1) / record_size;
}

#include <stdint.h>

#include "../src/ctl/request_id.h"
#include "test_util.h"

int main(void)
{
    uint32_t sequence = 0;
    uint64_t id = 0;
    NX_CHECK(nx_ctl_request_id_next(&sequence, &id));
    NX_CHECK(sequence == 1);
    NX_CHECK((uint32_t)id == 1);

    sequence = UINT32_MAX - 1;
    NX_CHECK(nx_ctl_request_id_next(&sequence, &id));
    NX_CHECK(sequence == UINT32_MAX);
    NX_CHECK((uint32_t)id == UINT32_MAX);
    NX_CHECK((id >> 32) != 0);

    id = 123;
    NX_CHECK(!nx_ctl_request_id_next(&sequence, &id));
    NX_CHECK(sequence == UINT32_MAX);
    NX_CHECK(id == 123);
    NX_CHECK(!nx_ctl_request_id_next(nullptr, &id));
    NX_CHECK(!nx_ctl_request_id_next(&sequence, nullptr));
    return nx_test_result();
}

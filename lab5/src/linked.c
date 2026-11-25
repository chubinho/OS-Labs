#include "commands.h"
#include "contracts.h"

int main(void)
{
    struct contracts api = {SinIntegral, GCF};
    return read_commands(&api, 0, 0);
}

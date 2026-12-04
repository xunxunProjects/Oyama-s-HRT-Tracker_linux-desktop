/* Standalone public-header check: include only oyama/pk/api.h. */
#include <oyama/pk/api.h>

int main(void)
{
    oyama_pk_params params;
    oyama_pk_result result;
    oyama_pk_params_defaults(&params);
    oyama_pk_result_init(&result, NULL, NULL, NULL, NULL, NULL, 0);
    return params.e2_kClear > 0.0 && result.length == 0 ? 0 : 1;
}

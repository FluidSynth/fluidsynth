
#include "utils/fluid_conv_tables.h"
#include "gentables/ConstExprArr.hpp"

#include "gcem.hpp"

struct ConcaveFunctor
{
    /* There seems to be an error in the specs. The equations are
       implemented according to the pictures on SF2.01 page 73. */
    static constexpr fluid_real_t calc(int i)
    {
        return static_cast<fluid_real_t>((i == 0)
            ? 0.0
            : ((i == FLUID_VEL_CB_SIZE - 1)
                ? 1.0
                : ((-200.0 * 2 / FLUID_PEAK_ATTENUATION) * gcem::log(((FLUID_VEL_CB_SIZE - 1) - i) / (FLUID_VEL_CB_SIZE - 1.0)) / static_cast<double>(GCEM_LOG_10))
                ));
    }
};

extern "C" const constexpr auto fluid_concave_tab_cpp = ConstExprArr<ConcaveFunctor, FLUID_VEL_CB_SIZE>::value;

extern "C" const fluid_real_t *const fluid_concave_tab = fluid_concave_tab_cpp;

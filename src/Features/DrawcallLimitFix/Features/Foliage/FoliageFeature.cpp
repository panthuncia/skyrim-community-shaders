// Foliage feature registration.

#include "Features/DrawcallLimitFix/Features/Foliage/Foliage.h"

namespace DCLF::Features::Foliage
{
	Api::Feature Feature()
	{
		return { "foliage", &RegisterPasses };
	}
}

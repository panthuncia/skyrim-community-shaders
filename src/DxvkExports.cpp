#include "DxvkExports.h"

const DxvkExports& DxvkExports::Get()
{
	static const DxvkExports empty{};
	return empty;
}

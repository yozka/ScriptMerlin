#include "sme_limits.h"

#include "sme/sme_error.h"

#include <string>

namespace sme
{

	void ReportTableTooLarge(Engine& engine)
	{
		engine.RuntimeError(error::Code::VM_TABLE_TOO_LARGE,
			"table is too large, the limit is " + std::to_string(SME_MAX_TABLE_SIZE) + " elements");
	}

	void ReportStringTooLong(Engine& engine)
	{
		engine.RuntimeError(error::Code::VM_STRING_TOO_LONG,
			"string is too long, the limit is " + std::to_string(SME_MAX_STRING_SIZE) + " bytes");
	}

}

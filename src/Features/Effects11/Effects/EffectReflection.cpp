#include "EffectReflection.h"

#include <cctype>

namespace EffectReflection
{
	namespace
	{
		bool IsBufferMember(const fx::Variable& a_variable)
		{
			return a_variable.type.cls == fx::TypeClass::Numeric || a_variable.type.cls == fx::TypeClass::Struct;
		}
	}

	std::string VariableAnnotation(const fx::Annotations& a_annotations, std::string_view a_name)
	{
		for (const auto& a : a_annotations)
			if (a.name == a_name && !a.text.empty())
				return a.text;
		for (const auto& a : a_annotations)
			if (a.name.size() == a_name.size() && _strnicmp(a.name.data(), a_name.data(), a_name.size()) == 0)
				return a.text;
		return {};
	}

	std::string ObjectAnnotation(const fx::Annotations& a_annotations, std::string_view a_name)
	{
		for (const auto& a : a_annotations)
			if (a.name == a_name)
				return a.text;
		return {};
	}

	bool IsVector(const fx::Type& a_type)
	{
		if (a_type.cls != fx::TypeClass::Numeric || a_type.matrix)
			return false;
		return a_type.cols > 1 || (!a_type.name.empty() && std::isdigit(static_cast<unsigned char>(a_type.name.back())));
	}

	std::vector<const fx::Variable*> Globals(const fx::EffectDesc& a_fx)
	{
		std::vector<const fx::Variable*> out;
		auto add = [&](auto a_take) {
			for (const auto& v : a_fx.variables)
				if (!v.modifiers.isStatic && a_take(v))
					out.push_back(&v);
		};
		add([](const fx::Variable& v) { return IsBufferMember(v) && v.cbuffer.empty(); });
		for (const auto& cb : a_fx.constantBuffers)
			add([&](const fx::Variable& v) { return IsBufferMember(v) && v.cbuffer == cb.name; });
		add([](const fx::Variable& v) { return !IsBufferMember(v); });
		return out;
	}

	std::vector<GroupView> Groups(const fx::EffectDesc& a_fx)
	{
		std::vector<GroupView> out;
		std::size_t ungrouped = SIZE_MAX;
		for (std::uint32_t t = 0; t < a_fx.techniques.size(); ++t) {
			const auto& technique = a_fx.techniques[t];
			if (technique.group.empty()) {
				if (ungrouped == SIZE_MAX) {
					ungrouped = out.size();
					out.push_back({});
				}
				out[ungrouped].techniques.push_back(t);
				continue;
			}
			const auto it = std::ranges::find_if(out, [&](const GroupView& g) { return g.group && g.group->name == technique.group; });
			if (it != out.end())
				continue;  // the group's techniques were listed with its first
			for (const auto& group : a_fx.groups)
				if (group.name == technique.group) {
					out.push_back({ &group, group.techniques });
					break;
				}
		}
		return out;
	}
}

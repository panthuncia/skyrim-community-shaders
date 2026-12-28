// The UI command stream's records: arguments and payloads come back as they were recorded, in call order.
#include "EnginePorts/Scaleform/UiCommand.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace RenderGraph::Engine::Scaleform;

namespace
{
	int failures = 0;
	void Check(bool a_ok, const char* a_what)
	{
		if (!a_ok) {
			std::printf("FAILED: %s\n", a_what);
			++failures;
		}
	}

	void ArgumentsComeBack()
	{
		UiCommandList list;
		list.Add<UiOp::BeginDisplay>({ .targets = -1, .videoModeSet = true, .readsEngineTargets = false });
		list.Add<UiOp::DrawIndexedTriList>({ .base = 1, .start = -2, .triangles = 3 });
		list.Add<UiOp::DrawLineStrip>({ .base = 4, .lines = 5 });
		list.Add<UiOp::LineStyleColor>({ .colour = 0xFF010203u });
		list.Add<UiOp::FillStyleGouraud>({ .type = 7, .texture0 = false, .texture1 = true, .texture2 = false });
		list.Add(UiOp::EndDisplay);
		Check(list.commands.size() == 6 && list.commands.back().op == UiOp::EndDisplay && list.payload.empty(), "one command a call");
		const auto display = list.commands[0].Get<UiOp::BeginDisplay>();
		Check(display.targets == -1 && display.videoModeSet && !display.readsEngineTargets, "BeginDisplay");
		const auto draw = list.commands[1].Get<UiOp::DrawIndexedTriList>();
		Check(draw.base == 1 && draw.start == -2 && draw.triangles == 3, "DrawIndexedTriList");
		const auto lines = list.commands[2].Get<UiOp::DrawLineStrip>();
		Check(lines.base == 4 && lines.lines == 5, "DrawLineStrip");
		Check(list.commands[3].Get<UiOp::LineStyleColor>().colour == 0xFF010203u, "LineStyleColor");
		const auto gouraud = list.commands[4].Get<UiOp::FillStyleGouraud>();
		Check(gouraud.type == 7 && !gouraud.texture0 && gouraud.texture1 && !gouraud.texture2, "FillStyleGouraud");
	}

	void PayloadsAreCopiedAndAligned()
	{
		UiCommandList list;
		std::uint8_t vertices[5]{ 1, 2, 3, 4, 5 };
		float matrix[6]{ 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f };
		list.Add<UiOp::SetVertexData>({ .count = 5, .format = 2, .present = true }, vertices, sizeof(vertices));
		list.Add(UiOp::SetMatrix, matrix, sizeof(matrix));
		// The caller's arrays may change once the call returns.
		vertices[0] = 9;
		matrix[0] = 9.0f;
		const auto& first = list.commands[0];
		const auto& second = list.commands[1];
		Check(first.size == 5 && list.At(first)[0] == std::byte{ 1 } && list.At(first)[4] == std::byte{ 5 }, "the array's bytes");
		float copied[6]{};
		std::memcpy(copied, list.At(second), sizeof(copied));
		Check(second.size == sizeof(matrix) && copied[0] == 1.0f && copied[5] == 6.0f, "the matrix's bytes");
		Check(first.payload % 16 == 0 && second.payload % 16 == 0, "payloads start at 16 bytes");
		const auto array = first.Get<UiOp::SetVertexData>();
		Check(array.count == 5 && array.format == 2 && array.present, "the array's arguments");
		list.Add(UiOp::SetWorld3D);
		Check(list.commands.back().size == 0, "a null matrix has no payload");
	}
}

int main()
{
	ArgumentsComeBack();
	PayloadsAreCopiedAndAligned();
	return failures ? 1 : 0;
}

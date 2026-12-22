#pragma once

// The built-in instruments made of physical building blocks (PhysicalNodes.cpp), as graphs a user can open and change.

#include "NoxAudio/NodeGraph.h"

#include <string>
#include <vector>

namespace NoxAudio
{
    const std::vector<std::string>& NaturalInstrumentNames();
    bool MakeNaturalInstrument(const std::string& name, NodeGraph& outGraph); // false: not one of them
}

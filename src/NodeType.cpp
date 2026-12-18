#include "NoxAudio/NodeType.h"
#include "NoxAudio/NodeGraph.h"

namespace NoxAudio
{
    std::vector<NodeTypeDesc>& NodeTypeRegistry::Types()
    {
        static std::vector<NodeTypeDesc> types;
        return types;
    }

    void NodeTypeRegistry::Register(NodeTypeDesc desc)
    {
        Types().push_back(std::move(desc));
    }

    const NodeTypeDesc* NodeTypeRegistry::Find(const std::string& domain, const std::string& typeName)
    {
        for (const NodeTypeDesc& type : Types())
        {
            if (type.Domain == domain && type.TypeName == typeName)
                return &type;
        }
        return nullptr;
    }

    void RegisterRerouteNodeType(const std::string& domain)
    {
        NodeTypeDesc desc;
        desc.TypeName = kRerouteNodeType;
        desc.Domain = domain;
        desc.Category = "Routing";
        desc.DefaultProperties.emplace_back(kRerouteTypeProperty, std::string());
        desc.NodePins = [](const std::unordered_map<std::string, NodeGraphValue>& properties, NodePinList& out)
        {
            const auto found = properties.find(kRerouteTypeProperty);
            const std::string* type = found != properties.end() ? std::get_if<std::string>(&found->second) : nullptr;
            const std::string pinType = type ? *type : std::string();
            out.Inputs = { { "In", pinType } };
            out.Outputs = { { "Out", pinType } };
        };
        NodeTypeRegistry::Register(std::move(desc));
    }

    namespace
    {
        // The name input `index` had in `version` of `type` (its fixed inputs, then its variable group repeated); empty if none.
        std::string OlderInputPinName(const NodeTypeDesc& type, uint32_t version, uint32_t index)
        {
            if (index < type.Inputs.size())
                return type.Inputs[index].Name;
            const std::vector<std::string>* group = nullptr;
            for (const auto& [olderVersion, names] : type.OlderVariableInputs)
                if (olderVersion == version)
                    group = &names;
            if (!group)
                return InputPin(type, index).Name; // the group was the same in that version
            if (group->empty())
                return {};
            const uint32_t variable = index - static_cast<uint32_t>(type.Inputs.size());
            return (*group)[variable % group->size()] + " " + std::to_string(variable / group->size());
        }

        uint32_t UpgradeGraphNodes(NodeGraph& graph, const std::string& domain)
        {
            uint32_t upgraded = 0;
            for (GraphNode& node : graph.Nodes)
            {
                for (NodeSubGraph& sub : node.SubGraphs)
                    upgraded += UpgradeGraphNodes(sub.Graph, sub.Graph.Domain.empty() ? domain : sub.Graph.Domain);
                if (node.TypeVersion == 0)
                    continue;
                const NodeTypeDesc* type = NodeTypeRegistry::Find(domain, node.TypeName);
                if (!type || node.TypeVersion >= type->Version)
                    continue;
                const NodePinList current = ResolveNodePins(*type, node.Properties);
                std::erase_if(graph.Links, [&](GraphLink& link)
                {
                    if (link.ToNode != node.Id)
                        return false;
                    const std::string name = OlderInputPinName(*type, node.TypeVersion, link.ToPin);
                    for (uint32_t pin = 0; pin < current.Inputs.size(); ++pin)
                    {
                        if (!name.empty() && current.Inputs[pin].Name == name)
                        {
                            link.ToPin = pin;
                            return false;
                        }
                    }
                    return true;
                });
                node.TypeVersion = 0;
                ++upgraded;
            }
            return upgraded;
        }
    }

    uint32_t UpgradeGraphNodes(NodeGraph& graph)
    {
        return UpgradeGraphNodes(graph, graph.Domain);
    }

    const std::vector<NodeTypeDesc>& NodeTypeRegistry::All()
    {
        return Types();
    }
}

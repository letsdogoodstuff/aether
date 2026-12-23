#include "gpu.h"

namespace test {

void shapes_outdoors(Stage& s) {
    s.add({{"DirectionalLight", "{}"}, {"Transform", R"({"rotation":{"deg":[-40,35,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":0.9})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[0,1,0],"scale":[2,2,2]})"}, {"Material", R"({"base_color":[0.8,0.1,0.05],"roughness":0.35})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-2.6,0.75,0.5],"scale":[1.5,1.5,1.5],"rotation":{"deg":[0,30,0]}})"}, {"Material", R"({"base_color":[0.1,0.3,0.7],"roughness":0.6})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[2.4,0.8,0.6],"scale":[1.6,1.6,1.6]})"}, {"Material", R"({"base_color":[1,0.78,0.34],"metallic":1,"roughness":0.2})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:cylinder"})"}, {"Transform", R"({"position":[-1.2,0.6,2.6],"scale":[0.8,1.2,0.8]})"}, {"Material", R"({"base_color":[0.2,0.6,0.25],"roughness":0.4})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:cone"})"}, {"Transform", R"({"position":[1,0.6,2.6],"scale":[1,1.2,1]})"}, {"Material", R"({"base_color":[0.9,0.6,0.1],"roughness":0.5})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:capsule"})"}, {"Transform", R"({"position":[3.4,0.9,-2],"scale":[1.8,1.8,1.8]})"}, {"Material", R"({"base_color":[0.9,0.9,0.9],"roughness":0.15})"}});
}

void room_at_night(Stage& s) {
    const auto box = [&](std::string at, std::string size, std::string material, std::string turn = "[0,0,0]") {
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":)" + at + R"(,"scale":)" + size + R"(,"rotation":{"deg":)" + turn + "}}"}, {"Material", material}});
    };
    const std::string plaster = R"({"base_color":[0.7,0.68,0.64],"roughness":0.9})";
    box("[0,-0.05,0]", "[6,0.1,5]", R"({"base_color":[0.35,0.22,0.13],"roughness":0.35})");
    box("[0,1.5,-2.55]", "[6,3,0.1]", plaster);
    box("[-3.05,1.5,0]", "[0.1,3,5]", R"({"base_color":[0.6,0.12,0.1],"roughness":0.9})");
    box("[3.05,1.5,0]", "[0.1,3,5]", R"({"base_color":[0.12,0.3,0.6],"roughness":0.9})");
    box("[-0.9,0.45,-0.6]", "[0.9,0.9,0.9]", plaster, "[0,20,0]");
    box("[1.2,0.75,-1.2]", "[0.8,1.5,0.8]", R"({"base_color":[0.9,0.9,0.9],"roughness":0.15,"metallic":1})", "[0,-25,0]");
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[0.3,0.35,0.6],"scale":[0.7,0.7,0.7]})"}, {"Material", R"({"base_color":[0.8,0.8,0.8],"roughness":0.25})"}});
    s.add({{"PointLight", R"({"lumens":800,"color":[1,0.75,0.45],"range":8,"source_radius":0.06})"}, {"Transform", R"({"position":[-1.9,1.5,0.9]})"}});
    s.add({{"SpotLight", R"({"lumens":900,"color":[0.6,0.8,1],"range":8,"inner_angle":{"deg":18},"outer_angle":{"deg":26},"source_radius":0.03})"}, {"Transform", R"({"position":[2.4,2.7,1.8],"rotation":{"deg":[-42,45,0]}})"}});
    s.add({{"RectLight", R"({"width":1.4,"height":0.7,"nits":900,"range":8})"}, {"Transform", R"({"position":[0,2.9,-0.6],"rotation":{"deg":[-90,0,0]}})"}});
}

void benchmark_outdoors(Stage& s) {
    const auto add = [&](std::string mesh, std::string at, std::string size, std::string material, std::string turn = "[0,0,0]") {
        s.add({{"MeshRenderer", R"({"mesh":"asset:)" + mesh + "\"}"}, {"Transform", R"({"position":)" + at + R"(,"scale":)" + size + R"(,"rotation":{"deg":)" + turn + "}}"}, {"Material", material}});
    };
    s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-39.9,36,0]}})"}});
    add("box", "[0,-0.275,0]", "[120,0.45,120]", R"({"base_color":[0.09,0.13,0.04],"roughness":0.9})");
    add("box", "[0,-0.025,0]", "[8,0.05,6]", R"({"base_color":[0.28,0.27,0.25],"roughness":0.7})");
    add("sphere", "[-2.2,0.5,0.3]", "[1,1,1]", R"({"base_color":[0.8,0.8,0.8],"roughness":0.8})");
    add("sphere", "[-0.8,0.5,0.9]", "[1,1,1]", R"({"base_color":[0.9,0.9,0.9],"roughness":0.05,"metallic":1})");
    add("sphere", "[0.5,0.4,1.5]", "[0.8,0.8,0.8]", R"({"base_color":[1,0.77,0.34],"roughness":0.3,"metallic":1})");
    add("box", "[1.8,0.45,0.4]", "[0.9,0.9,0.9]", R"({"base_color":[0.55,0.04,0.03],"roughness":0.35})", "[0,30,0]");
    for (const char* x : {"-2.4", "-0.8", "0.8", "2.4"}) add("cylinder", std::string("[") + x + ",1.21,-2.2]", "[0.36,2.42,0.36]", R"({"base_color":[0.3,0.27,0.22],"roughness":0.9})");
    add("box", "[0,2.57,-2.2]", "[5.5,0.3,0.6]", R"({"base_color":[0.3,0.27,0.22],"roughness":0.9})");
}

}  // namespace test

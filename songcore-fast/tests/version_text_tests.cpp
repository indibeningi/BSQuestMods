#include "Utils/VersionText.hpp"
#include <iostream>
#include <random>
#include <regex>
#include <string>

// Compares the hand written search with the regular expression it replaced,
// followed by System.Version's parsing rules.
static std::optional<std::array<int, 3>> reference(const std::string& data) {
    static const std::regex expression(R"("_?version"\s*:\s*"[0-9]+\.[0-9]+\.?[0-9]?")");
    std::smatch match;
    const auto head = data.substr(0, 50);
    if (!std::regex_search(head, match, expression)) return std::nullopt;
    auto text = match[0].str();
    text.pop_back();
    text = text.substr(text.find_last_of('"') + 1);
    std::smatch numbers;
    static const std::regex system(R"(([0-9]+)\.([0-9]+)(\.([0-9]+))?)");
    if (!std::regex_match(text, numbers, system)) return std::nullopt;
    try {
        return std::array<int, 3>{std::stoi(numbers[1]), std::stoi(numbers[2]),
            numbers[4].matched ? std::stoi(numbers[4]) : -1};
    } catch (const std::out_of_range&) { return std::nullopt; }
}
static int failures = 0;
static void same(const std::string& data) {
    if (SongCore::Utils::ParseVersionText(std::string_view(data).substr(0, 50)) == reference(data)) return;
    if (++failures < 10) std::cerr << "differs: " << data << '\n';
}
int main() {
    for (const char* text : {R"({"_version":"2.0.0","_songName":"a"})", R"({"version": "4.0.0"})",
            R"({ "_version" : "2.1" })", R"({"_version":"2.0."})", R"({"_version":"2.0.12"})",
            R"({"songversion":"1.0","_version":"3.0.0"})", R"({"__version":"2.0.0"})", R"(version":"2.0.0")",
            R"({"_version":"99999999999.0"})", R"({"_version":2})", "", "{}",
            "{\r\n\t\"_version\"\t:\r\n \"2.6.0\"}", R"({"_songName":"x","_songSubName":"yyyyyyyy","_version":"2.0.0"})"})
        same(text);
    std::mt19937 random(7);
    const std::string pieces[] = {"{", "\"", "_", "version", "\"version\"", "\"_version\"", ":", " ", "\n",
        "2", "4", "0", ".", "x", ",", "\"2.0.0\"", "\"4.0\""};
    for (int i = 0; i < 200000; ++i) {
        std::string text;
        for (int n = random() % 14; n > 0; --n) text += pieces[random() % std::size(pieces)];
        same(text);
    }
    if (failures) return 1;
    std::cout << "version text matches the previous expression\n";
}

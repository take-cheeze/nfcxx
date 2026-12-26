// PATHB-ONLY: names in UTF-8
// EXPECT: 0
// NFCXX-FLAGS: -std=c++26 -freflection
// Names outside ASCII are given in UTF-8, and data_member_spec takes them (magic_enum)
#include <meta>
#include <string_view>
enum class 言語 { 日本語 = 10, TVÅ };
static_assert(std::meta::identifier_of(^^言語::日本語) == "日本語");
static_assert(std::meta::u8identifier_of(^^言語::日本語) == u8"日本語");
static_assert(std::meta::display_string_of(^^言語) == "言語");
#if __GNUC__ >= 16   // (the front end's own <meta>, with an older library, takes no string for .name)
struct Made;
consteval { std::meta::define_aggregate(^^Made, {std::meta::data_member_spec(^^int, {.name = std::string_view("größe")}), std::meta::data_member_spec(^^int, {.name = std::u8string_view(u8"ñ")})}); }
static_assert(std::meta::identifier_of(std::meta::nonstatic_data_members_of(^^Made, std::meta::access_context::unchecked())[1]) == "ñ");
static_assert(Made{.größe = 3, .ñ = 4}.ñ == 4);
#endif
int main() {
  return std::string_view(std::define_static_string(std::meta::identifier_of(^^言語::TVÅ))) == "TV\u00c5" ? 0 : 1;
}

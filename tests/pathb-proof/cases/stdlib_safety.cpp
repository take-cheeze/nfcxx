#include <optional>
#include <vector>

int opt_unchecked(std::optional<int> o) {
    return *o;
}

int opt_checked(std::optional<int> o) {
    if (o.has_value()) {
        return *o;
    }
    return 0;
}

int vec_unchecked(std::vector<int>& v, unsigned long i) {
    return v[i];
}

int vec_checked(std::vector<int>& v, unsigned long i) {
    if (i < v.size()) {
        return v[i];
    }
    return 0;
}

int dangling_ref(std::vector<int>& v) {
    int& r = v[0];
    v.push_back(1);
    return r;
}

int safe_at_noexcept(std::vector<int>& v, unsigned long i) noexcept {
    return v.at(i);
}

export module shapes;

export namespace shapes {

struct Rect {
    int width = 0;
    int height = 0;
};

constexpr int area(Rect r) {
    return r.width * r.height;
}

constexpr int perimeter(Rect r) {
    return 2 * (r.width + r.height);
}

} // namespace shapes

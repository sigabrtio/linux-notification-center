// Verifies that cgrapht is wired in through //src/lib and compiles with this project's flags.
#include <catch2/catch_test_macros.hpp>

#include <string>

#include "cgrapht/commons.hpp"
#include "cgrapht/default_edge.hpp"
#include "cgrapht/graph.hpp"
#include "cgrapht/models.hpp"

TEST_CASE("cgrapht Result utility is usable") {
    using IntResult = cgrapht::Result<int, std::string>;

    auto ok = IntResult::success(42);
    REQUIRE(ok.is_ok());
    CHECK(ok.get_ok() == 42);

    auto err = IntResult::error("boom");
    REQUIRE_FALSE(err.is_ok());
    CHECK(err.get_error() == "boom");
}

TEST_CASE("cgrapht Hashable concept is usable") {
    STATIC_CHECK(cgrapht::Hashable<int>);
    STATIC_CHECK(cgrapht::Hashable<std::string>);
}

TEST_CASE("cgrapht DirectedGraph is usable") {
    cgrapht::DirectedGraph<int, cgrapht::DefaultEdge> graph;
    auto a = graph.add_vertex(1);
    auto b = graph.add_vertex(2);
    REQUIRE(a.is_ok());
    REQUIRE(b.is_ok());
    REQUIRE(graph.add_edge(a.get_ok(), b.get_ok(), cgrapht::DefaultEdge{1}).is_ok());
    CHECK(graph.get_children(a.get_ok()).is_ok());
}

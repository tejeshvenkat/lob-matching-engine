#include "lob/types.hpp"
#include "test.hpp"
TEST(placeholder) { CHECK(lob::Price{1} < lob::Price{2}); }

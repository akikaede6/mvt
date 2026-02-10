#include <gtest/gtest.h>

#include <string>

#include "util/xlsx.h"
#include "util/zip.h"

TEST(xlsx, parses_shared_strings_and_numbers) {
  const std::string shared =
      "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
      "<sst xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" count=\"2\" uniqueCount=\"2\">"
      "<si><t>Name</t></si>"
      "<si><t>Alice &amp; Bob</t></si>"
      "</sst>";

  const std::string sheet =
      "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
      "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
      "<sheetData>"
      "<row r=\"1\">"
      "<c r=\"A1\" t=\"s\"><v>0</v></c>"
      "<c r=\"B1\" t=\"inlineStr\"><is><t>Age</t></is></c>"
      "</row>"
      "<row r=\"2\">"
      "<c r=\"A2\" t=\"s\"><v>1</v></c>"
      "<c r=\"B2\"><v>18</v></c>"
      "</row>"
      "</sheetData>"
      "</worksheet>";

  mwt::util::ZipBuilder zb;
  zb.add_file("xl/sharedStrings.xml", shared);
  zb.add_file("xl/worksheets/sheet1.xml", sheet);
  const std::string xlsx = zb.finish();

  const auto rows = mwt::util::parse_xlsx(xlsx);
  ASSERT_EQ(rows.size(), 2u);
  ASSERT_EQ(rows[0].size(), 2u);
  EXPECT_EQ(rows[0][0], "Name");
  EXPECT_EQ(rows[0][1], "Age");
  ASSERT_EQ(rows[1].size(), 2u);
  EXPECT_EQ(rows[1][0], "Alice & Bob");
  EXPECT_EQ(rows[1][1], "18");
}


// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "platform/device_tree.h"

#include <string.h>

//  The boards' device trees, as the firmware loads them from the boot partition (before it fills in MACs and
//      memory).  The test build runs from rpibaremetalos/.

#define EMBED_DTB(symbol, file)                                                                                        \
    __asm__(".section .rodata\n.balign 8\n.global " #symbol "\n" #symbol ":\n.incbin \"" file "\"\n.global " #symbol    \
            "_end\n" #symbol "_end:\n.byte 0\n.previous\n");                                                           \
    extern "C" const uint8_t symbol[];                                                                                 \
    extern "C" const uint8_t symbol##_end[];

EMBED_DTB(test_dtb_rpi3, "redistrib/bcm2710-rpi-3-b-plus.dtb")
EMBED_DTB(test_dtb_rpi4, "redistrib/bcm2711-rpi-4-b.dtb")
EMBED_DTB(test_dtb_rpi5, "redistrib/bcm2712-rpi-5-b.dtb")
EMBED_DTB(test_dtb_rpi5_d0, "redistrib/bcm2712d0-rpi-5-b.dtb")

namespace
{
    struct BoardTree
    {
        const uint8_t *start;
        const uint8_t *end;
        uint32_t nodes;
        uint32_t properties;
    };

    //  Counts from an independent reader of the same files.

    const BoardTree BOARD_TREES[] = {
        {test_dtb_rpi3, test_dtb_rpi3_end, 163, 1032},
        {test_dtb_rpi4, test_dtb_rpi4_end, 318, 1709},
        {test_dtb_rpi5, test_dtb_rpi5_end, 318, 2336},
        {test_dtb_rpi5_d0, test_dtb_rpi5_d0_end, 318, 2336},
    };

    size_t SizeOf(const BoardTree &tree)
    {
        return static_cast<size_t>(tree.end - tree.start);
    }

    void CountTree(const DeviceTree &tree, const DeviceTreeNode &node, uint32_t &nodes, uint32_t &properties)
    {
        nodes++;

        DeviceTreeProperty property;

        for (bool found = tree.FirstProperty(node, property); found; found = tree.NextProperty(property))
        {
            properties++;
        }

        DeviceTreeNode child;

        for (bool found = tree.FirstChild(node, child); found; found = tree.NextSibling(child, child))
        {
            CountTree(tree, child, nodes, properties);
        }
    }

    //  Builds small blobs for the cases the boards' trees don't have.

    class BlobBuilder
    {
    public:
        static constexpr size_t CAPACITY = 4096;

        BlobBuilder()
        {
            memset(structure_, 0, sizeof(structure_));
            memset(strings_, 0, sizeof(strings_));
            memset(blob_, 0, sizeof(blob_));
        }

        void BeginNode(const char *name)
        {
            Word(1);

            const size_t length = strnlen(name, 64) + 1;

            memcpy(structure_ + struct_size_, name, length);
            struct_size_ += (length + 3) & ~static_cast<size_t>(3);
        }

        void EndNode()
        {
            Word(2);
        }

        void Nop()
        {
            Word(4);
        }

        void End()
        {
            Word(9);
        }

        void Property(const char *name, const void *value, uint32_t length)
        {
            Word(3);
            Word(length);
            Word(AddString(name));
            memcpy(structure_ + struct_size_, value, length);
            struct_size_ += (length + 3) & ~static_cast<size_t>(3);
        }

        void PropertyString(const char *name, const char *value)
        {
            Property(name, value, static_cast<uint32_t>(strnlen(value, 256) + 1));
        }

        void Word(uint32_t value)
        {
            Put(structure_ + struct_size_, value);
            struct_size_ += 4;
        }

        //  Lays the blob out: header, structure block, strings block.

        const uint8_t *Build(size_t &size)
        {
            const uint32_t struct_offset = DeviceTree::HEADER_SIZE + 8; //  a reserve map with its terminator
            const uint32_t strings_offset = struct_offset + static_cast<uint32_t>(struct_size_);
            const uint32_t total = strings_offset + static_cast<uint32_t>(strings_size_);

            Put(blob_ + 0, DeviceTree::MAGIC);
            Put(blob_ + 4, total);
            Put(blob_ + 8, struct_offset);
            Put(blob_ + 12, strings_offset);
            Put(blob_ + 16, DeviceTree::HEADER_SIZE);
            Put(blob_ + 20, 17);
            Put(blob_ + 24, 16);
            Put(blob_ + 32, static_cast<uint32_t>(strings_size_));
            Put(blob_ + 36, static_cast<uint32_t>(struct_size_));
            memcpy(blob_ + struct_offset, structure_, struct_size_);
            memcpy(blob_ + strings_offset, strings_, strings_size_);

            size = total;

            return blob_;
        }

        uint8_t *Blob()
        {
            return blob_;
        }

        static void Put(uint8_t *at, uint32_t value)
        {
            at[0] = static_cast<uint8_t>(value >> 24);
            at[1] = static_cast<uint8_t>(value >> 16);
            at[2] = static_cast<uint8_t>(value >> 8);
            at[3] = static_cast<uint8_t>(value);
        }

    private:
        uint8_t structure_[CAPACITY];
        uint8_t strings_[CAPACITY];
        uint8_t blob_[3 * CAPACITY];
        size_t struct_size_ = 0;
        size_t strings_size_ = 0;

        uint32_t AddString(const char *name)
        {
            const uint32_t offset = static_cast<uint32_t>(strings_size_);
            const size_t length = strnlen(name, 64) + 1;

            memcpy(strings_ + strings_size_, name, length);
            strings_size_ += length;

            return offset;
        }
    };

    //  A minimal valid tree: / { model = "m"; cell = <0x12345678>; child@1 { leaf { } } ; other { } }

    void BuildSmallTree(BlobBuilder &builder)
    {
        const uint8_t cell[] = {0x12, 0x34, 0x56, 0x78};

        builder.BeginNode("");
        builder.PropertyString("model", "m");
        builder.Property("cell", cell, sizeof(cell));
        builder.BeginNode("child@1");
        builder.BeginNode("leaf");
        builder.EndNode();
        builder.EndNode();
        builder.BeginNode("other");
        builder.EndNode();
        builder.EndNode();
        builder.End();
    }

    DeviceTree::OpenResult OpenBuilt(BlobBuilder &builder, DeviceTree &tree)
    {
        size_t size;
        const uint8_t *blob = builder.Build(size);

        return tree.Open(blob, size);
    }

    int Result(DeviceTree::OpenResult result)
    {
        return static_cast<int>(result);
    }

    const int SUCCESS = static_cast<int>(DeviceTree::OpenResult::SUCCESS);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DeviceTreeOpenTests)
    {};
#pragma GCC diagnostic pop

    TEST(DeviceTreeOpenTests, BoardTreesOpenWithTheirTotalSize)
    {
        for (const BoardTree &board : BOARD_TREES)
        {
            DeviceTree tree;

            CHECK_EQUAL(SUCCESS, Result(tree.Open(board.start, SizeOf(board))));
            CHECK_TRUE(tree.IsValid());
            CHECK_EQUAL(SizeOf(board), tree.TotalSize());
            POINTERS_EQUAL(board.start, tree.Blob());
        }
    }

    TEST(DeviceTreeOpenTests, DefaultConstructedTreeFindsNothing)
    {
        DeviceTree tree;
        DeviceTreeNode node;
        DeviceTreeProperty property;

        CHECK_FALSE(tree.IsValid());
        CHECK_FALSE(tree.Root(node));
        CHECK_FALSE(tree.FindNode("/", node));
        node.offset = 0;
        CHECK_FALSE(tree.FirstChild(node, node));
        CHECK_FALSE(tree.FirstProperty(node, property));
        STRCMP_EQUAL("", tree.NodeName(node));
    }

    TEST(DeviceTreeOpenTests, HeaderProblemsAreRefused)
    {
        uint8_t copy[96 * 1024];
        const size_t size = SizeOf(BOARD_TREES[2]);

        DeviceTree tree;

        CHECK_EQUAL(Result(DeviceTree::OpenResult::TOO_SMALL), Result(tree.Open(nullptr, 100)));
        CHECK_EQUAL(Result(DeviceTree::OpenResult::TOO_SMALL), Result(tree.Open(BOARD_TREES[2].start, 39)));
        CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_TOTAL_SIZE), Result(tree.Open(BOARD_TREES[2].start, size - 1)));

        memcpy(copy, BOARD_TREES[2].start, size);
        copy[0] = 0xD0;
        copy[3] = 0xEE;
        CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_MAGIC), Result(tree.Open(copy, size)));

        memcpy(copy, BOARD_TREES[2].start, size);
        BlobBuilder::Put(copy + 20, 16);
        CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_VERSION), Result(tree.Open(copy, size)));

        memcpy(copy, BOARD_TREES[2].start, size);
        BlobBuilder::Put(copy + 24, 18);
        CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_VERSION), Result(tree.Open(copy, size)));

        memcpy(copy, BOARD_TREES[2].start, size);
        BlobBuilder::Put(copy + 4, 20);
        CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_TOTAL_SIZE), Result(tree.Open(copy, size)));

        memcpy(copy, BOARD_TREES[2].start, size);
        BlobBuilder::Put(copy + 36, 0xFFFFFFF0);
        CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_BLOCKS), Result(tree.Open(copy, size)));

        memcpy(copy, BOARD_TREES[2].start, size);
        BlobBuilder::Put(copy + 8, 58);
        CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_BLOCKS), Result(tree.Open(copy, size)));

        memcpy(copy, BOARD_TREES[2].start, size);
        BlobBuilder::Put(copy + 32, static_cast<uint32_t>(size));
        CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_BLOCKS), Result(tree.Open(copy, size)));

        CHECK_FALSE(tree.IsValid());
    }

    TEST(DeviceTreeOpenTests, MalformedStructuresAreRefused)
    {
        const DeviceTree::OpenResult BAD = DeviceTree::OpenResult::BAD_STRUCTURE;
        const uint8_t four[] = {1, 2, 3, 4};

        {
            BlobBuilder builder; //  a node never closed
            builder.BeginNode("");
            builder.BeginNode("open");
            builder.EndNode();
            builder.End();
            DeviceTree tree;
            CHECK_EQUAL(Result(BAD), Result(OpenBuilt(builder, tree)));
        }
        {
            BlobBuilder builder; //  closed once too often
            builder.BeginNode("");
            builder.EndNode();
            builder.EndNode();
            builder.End();
            DeviceTree tree;
            CHECK_EQUAL(Result(BAD), Result(OpenBuilt(builder, tree)));
        }
        {
            BlobBuilder builder; //  two roots
            builder.BeginNode("");
            builder.EndNode();
            builder.BeginNode("");
            builder.EndNode();
            builder.End();
            DeviceTree tree;
            CHECK_EQUAL(Result(BAD), Result(OpenBuilt(builder, tree)));
        }
        {
            BlobBuilder builder; //  a property outside any node
            builder.Property("p", four, sizeof(four));
            builder.BeginNode("");
            builder.EndNode();
            builder.End();
            DeviceTree tree;
            CHECK_EQUAL(Result(BAD), Result(OpenBuilt(builder, tree)));
        }
        {
            BlobBuilder builder; //  no END token
            builder.BeginNode("");
            builder.EndNode();
            DeviceTree tree;
            CHECK_EQUAL(Result(BAD), Result(OpenBuilt(builder, tree)));
        }
        {
            BlobBuilder builder; //  an unknown token
            builder.BeginNode("");
            builder.Word(7);
            builder.EndNode();
            builder.End();
            DeviceTree tree;
            CHECK_EQUAL(Result(BAD), Result(OpenBuilt(builder, tree)));
        }
        {
            BlobBuilder builder; //  nesting deeper than MAX_DEPTH
            for (uint32_t i = 0; i <= DeviceTree::MAX_DEPTH; i++)
            {
                builder.BeginNode("n");
            }
            for (uint32_t i = 0; i <= DeviceTree::MAX_DEPTH; i++)
            {
                builder.EndNode();
            }
            builder.End();
            DeviceTree tree;
            CHECK_EQUAL(Result(BAD), Result(OpenBuilt(builder, tree)));
        }
    }

    TEST(DeviceTreeOpenTests, PropertiesOutsideTheirBlocksAreRefused)
    {
        const uint8_t four[] = {1, 2, 3, 4};

        {
            BlobBuilder builder; //  a name offset past the strings block
            builder.BeginNode("");
            builder.Word(3);
            builder.Word(4);
            builder.Word(5000);
            builder.Word(0);
            builder.EndNode();
            builder.End();
            DeviceTree tree;
            CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_STRUCTURE), Result(OpenBuilt(builder, tree)));
        }
        {
            BlobBuilder builder; //  a value longer than the structure block
            builder.BeginNode("");
            builder.Property("p", four, sizeof(four));
            builder.EndNode();
            builder.End();
            size_t size;
            uint8_t *blob = const_cast<uint8_t *>(builder.Build(size));
            BlobBuilder::Put(blob + DeviceTree::HEADER_SIZE + 8 + 8 + 4, 0x7FFFFFF0); //  the property's length
            DeviceTree tree;
            CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_STRUCTURE), Result(tree.Open(blob, size)));
        }
        {
            BlobBuilder builder; //  a node name running off the end of the structure block
            builder.BeginNode("");
            builder.Word(1);
            builder.Word(0x41414141);
            DeviceTree tree;
            CHECK_EQUAL(Result(DeviceTree::OpenResult::BAD_STRUCTURE), Result(OpenBuilt(builder, tree)));
        }
    }

    TEST(DeviceTreeOpenTests, CorruptedBoardTreesNeverReadOutside)
    {
        //  Random bits flipped past the header: Open either refuses the blob or gives a tree whose every node and
        //      property can be walked.

        static uint8_t copy[96 * 1024];
        const BoardTree &board = BOARD_TREES[2];
        const size_t size = SizeOf(board);
        uint64_t state = 0x9E3779B97F4A7C15ull;
        uint32_t refused = 0;

        for (uint32_t round = 0; round < 400; round++)
        {
            memcpy(copy, board.start, size);

            for (uint32_t flip = 0; flip < 1 + (round % 8); flip++)
            {
                state ^= state << 13;
                state ^= state >> 7;
                state ^= state << 17;

                const size_t at = DeviceTree::HEADER_SIZE + (state % (size - DeviceTree::HEADER_SIZE));
                copy[at] ^= static_cast<uint8_t>(1u << ((state >> 32) % 8));
            }

            DeviceTree tree;

            if (tree.Open(copy, size) != DeviceTree::OpenResult::SUCCESS)
            {
                refused++;
                continue;
            }

            DeviceTreeNode root;
            uint32_t nodes = 0;
            uint32_t properties = 0;

            CHECK_TRUE(tree.Root(root));
            CountTree(tree, root, nodes, properties);
            CHECK_TRUE(nodes > 0);
        }

        CHECK_TRUE(refused > 0);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DeviceTreeWalkTests)
    {};
#pragma GCC diagnostic pop

    TEST(DeviceTreeWalkTests, WalkVisitsEveryNodeAndProperty)
    {
        for (const BoardTree &board : BOARD_TREES)
        {
            DeviceTree tree;
            DeviceTreeNode root;
            uint32_t nodes = 0;
            uint32_t properties = 0;

            CHECK_EQUAL(SUCCESS, Result(tree.Open(board.start, SizeOf(board))));
            CHECK_TRUE(tree.Root(root));
            STRCMP_EQUAL("", tree.NodeName(root));
            CountTree(tree, root, nodes, properties);
            CHECK_EQUAL(board.nodes, nodes);
            CHECK_EQUAL(board.properties, properties);
        }
    }

    TEST(DeviceTreeWalkTests, ChildrenComeInOrderAndLeavesHaveNone)
    {
        BlobBuilder builder;
        BuildSmallTree(builder);
        DeviceTree tree;
        DeviceTreeNode root, child, leaf, sibling;

        CHECK_EQUAL(SUCCESS, Result(OpenBuilt(builder, tree)));
        CHECK_TRUE(tree.Root(root));
        CHECK_TRUE(tree.FirstChild(root, child));
        STRCMP_EQUAL("child@1", tree.NodeName(child));
        CHECK_TRUE(tree.FirstChild(child, leaf));
        STRCMP_EQUAL("leaf", tree.NodeName(leaf));
        CHECK_FALSE(tree.FirstChild(leaf, sibling));
        CHECK_FALSE(tree.NextSibling(leaf, sibling));
        CHECK_TRUE(tree.NextSibling(child, sibling));
        STRCMP_EQUAL("other", tree.NodeName(sibling));
        CHECK_FALSE(tree.NextSibling(sibling, sibling));
        CHECK_FALSE(tree.NextSibling(root, sibling));
    }

    TEST(DeviceTreeWalkTests, NopsAnywhereAreSkipped)
    {
        BlobBuilder builder;

        builder.Nop();
        builder.BeginNode("");
        builder.Nop();
        builder.PropertyString("model", "m");
        builder.Nop();
        builder.PropertyString("second", "s");
        builder.Nop();
        builder.BeginNode("a");
        builder.EndNode();
        builder.Nop();
        builder.BeginNode("b");
        builder.EndNode();
        builder.EndNode();
        builder.Nop();
        builder.End();

        DeviceTree tree;
        DeviceTreeNode root, node;
        DeviceTreeProperty property;

        CHECK_EQUAL(SUCCESS, Result(OpenBuilt(builder, tree)));
        CHECK_TRUE(tree.Root(root));
        CHECK_TRUE(tree.FirstProperty(root, property));
        STRCMP_EQUAL("model", property.name);
        CHECK_TRUE(tree.NextProperty(property));
        STRCMP_EQUAL("second", property.name);
        CHECK_FALSE(tree.NextProperty(property));
        CHECK_TRUE(tree.FindNode("/b", node));
        STRCMP_EQUAL("b", tree.NodeName(node));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DeviceTreeLookupTests)
    {};
#pragma GCC diagnostic pop

    TEST(DeviceTreeLookupTests, FindsThePi5WiFiNodeAndItsMACProperty)
    {
        DeviceTree tree;
        DeviceTreeNode wifi;
        DeviceTreeProperty mac;
        const char *compatible = nullptr;

        CHECK_EQUAL(SUCCESS, Result(tree.Open(test_dtb_rpi5, SizeOf(BOARD_TREES[2]))));
        CHECK_TRUE(tree.FindNode("/axi/mmc@1100000/wifi@1", wifi));
        STRCMP_EQUAL("wifi@1", tree.NodeName(wifi));
        CHECK_TRUE(tree.FindProperty(wifi, "local-mac-address", mac));
        CHECK_EQUAL(6, mac.length);
        CHECK_TRUE(tree.ReadString(wifi, "compatible", compatible));
        STRCMP_EQUAL("brcm,bcm4329-fmac", compatible);
    }

    TEST(DeviceTreeLookupTests, ReadsCellsAndStrings)
    {
        DeviceTree tree;
        DeviceTreeNode root, controller;
        DeviceTreeProperty reg;
        uint32_t cells = 0;
        const char *model = nullptr;

        CHECK_EQUAL(SUCCESS, Result(tree.Open(test_dtb_rpi5, SizeOf(BOARD_TREES[2]))));
        CHECK_TRUE(tree.FindNode("/", root));
        CHECK_TRUE(tree.ReadString(root, "model", model));
        STRCMP_EQUAL("Raspberry Pi 5", model);
        CHECK_TRUE(tree.ReadU32(root, "#address-cells", cells));
        CHECK_EQUAL(2, cells);

        CHECK_TRUE(tree.FindNode("/axi/mmc@1100000", controller));
        CHECK_TRUE(tree.FindProperty(controller, "reg", reg));
        CHECK_EQUAL(32, reg.length);
        CHECK_EQUAL(0x10, DeviceTree::BigEndian32(reg.value));
        CHECK_EQUAL(0x01100000, DeviceTree::BigEndian32(reg.value + 4));

        CHECK_EQUAL(SUCCESS, Result(tree.Open(test_dtb_rpi4, SizeOf(BOARD_TREES[1]))));
        CHECK_TRUE(tree.Root(root));
        CHECK_TRUE(tree.ReadString(root, "model", model));
        STRCMP_EQUAL("Raspberry Pi 4 Model B", model);
    }

    TEST(DeviceTreeLookupTests, WrongSizedOrUnterminatedValuesAreNotRead)
    {
        BlobBuilder builder;
        const uint8_t three[] = {1, 2, 3};
        const char unterminated[] = {'a', 'b'};

        builder.BeginNode("");
        builder.Property("short", three, sizeof(three));
        builder.Property("text", unterminated, sizeof(unterminated));
        builder.Property("empty", three, 0);
        builder.EndNode();
        builder.End();

        DeviceTree tree;
        DeviceTreeNode root;
        uint32_t value = 0;
        const char *text = nullptr;

        CHECK_EQUAL(SUCCESS, Result(OpenBuilt(builder, tree)));
        CHECK_TRUE(tree.Root(root));
        CHECK_FALSE(tree.ReadU32(root, "short", value));
        CHECK_FALSE(tree.ReadString(root, "text", text));
        CHECK_FALSE(tree.ReadString(root, "empty", text));
        CHECK_FALSE(tree.ReadU32(root, "missing", value));
    }

    TEST(DeviceTreeLookupTests, ComponentsWithoutUnitAddressesMatchTheFirstNode)
    {
        DeviceTree tree;
        DeviceTreeNode node;

        CHECK_EQUAL(SUCCESS, Result(tree.Open(test_dtb_rpi5, SizeOf(BOARD_TREES[2]))));
        CHECK_TRUE(tree.FindNode("/cpus/cpu", node));
        STRCMP_EQUAL("cpu@0", tree.NodeName(node));
        CHECK_TRUE(tree.FindNode("/cpus/cpu@2", node));
        STRCMP_EQUAL("cpu@2", tree.NodeName(node));
        CHECK_TRUE(tree.FindNode("/axi/mmc/wifi", node));
        CHECK_FALSE(tree.FindNode("/cpus/cp", node));
        CHECK_FALSE(tree.FindNode("/cpus/cpu@0x", node));
        CHECK_FALSE(tree.FindNode("/cpus/cpu@9", node));
    }

    TEST(DeviceTreeLookupTests, PathsAreForgivingOfSlashesButNotOfMissingNodes)
    {
        DeviceTree tree;
        DeviceTreeNode node;

        CHECK_EQUAL(SUCCESS, Result(tree.Open(test_dtb_rpi5, SizeOf(BOARD_TREES[2]))));
        CHECK_TRUE(tree.FindNode("/", node));
        STRCMP_EQUAL("", tree.NodeName(node));
        CHECK_TRUE(tree.FindNode("//axi//mmc@1100000/", node));
        STRCMP_EQUAL("mmc@1100000", tree.NodeName(node));
        CHECK_FALSE(tree.FindNode("", node));
        CHECK_FALSE(tree.FindNode(nullptr, node));
        CHECK_FALSE(tree.FindNode("/nothing", node));
        CHECK_FALSE(tree.FindNode("/axi/mmc@1100000/wifi@1/deeper", node));
    }

    TEST(DeviceTreeLookupTests, AliasesStartAPath)
    {
        DeviceTree tree;
        DeviceTreeNode node;

        CHECK_EQUAL(SUCCESS, Result(tree.Open(test_dtb_rpi4, SizeOf(BOARD_TREES[1]))));
        CHECK_TRUE(tree.FindNode("mmc1", node));
        STRCMP_EQUAL("mmcnr@7e300000", tree.NodeName(node));
        CHECK_FALSE(tree.FindNode("mmc1/wifi@1", node)); //  the firmware's tree has no WiFi child on the Pi 4
        CHECK_FALSE(tree.FindNode("nosuchalias", node));
        CHECK_FALSE(tree.FindNode("mmc1/nothing", node));
    }

    TEST(DeviceTreeLookupTests, AnAliasThatIsNotAPathIsRefused)
    {
        BlobBuilder builder;

        builder.BeginNode("");
        builder.BeginNode("aliases");
        builder.PropertyString("relative", "soc/uart");
        builder.Property("unterminated", "/x", 2);
        builder.PropertyString("good", "/x");
        builder.EndNode();
        builder.BeginNode("x");
        builder.BeginNode("y@3");
        builder.EndNode();
        builder.EndNode();
        builder.EndNode();
        builder.End();

        DeviceTree tree;
        DeviceTreeNode node;

        CHECK_EQUAL(SUCCESS, Result(OpenBuilt(builder, tree)));
        CHECK_FALSE(tree.FindNode("relative", node));
        CHECK_FALSE(tree.FindNode("unterminated", node));
        CHECK_TRUE(tree.FindNode("good", node));
        STRCMP_EQUAL("x", tree.NodeName(node));
        CHECK_TRUE(tree.FindNode("good/y", node));
        STRCMP_EQUAL("y@3", tree.NodeName(node));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DeviceTreePhandleTests)
    {};
#pragma GCC diagnostic pop

    //  Checks every node with a phandle below 'node' is the one FindNodeByPhandle finds; returns how many there were.

    uint32_t CheckPhandlesBelow(const DeviceTree &tree, const DeviceTreeNode &node)
    {
        uint32_t found = 0;
        uint32_t phandle;

        if (tree.ReadU32(node, "phandle", phandle))
        {
            DeviceTreeNode by_phandle;

            CHECK_TRUE(tree.FindNodeByPhandle(phandle, by_phandle));
            CHECK_EQUAL(node.offset, by_phandle.offset);
            found++;
        }

        DeviceTreeNode child;

        for (bool more = tree.FirstChild(node, child); more; more = tree.NextSibling(child, child))
        {
            found += CheckPhandlesBelow(tree, child);
        }

        return found;
    }

    TEST(DeviceTreePhandleTests, EveryPhandleFindsItsOwnNode)
    {
        for (const BoardTree &board : BOARD_TREES)
        {
            DeviceTree tree;
            DeviceTreeNode root;

            CHECK_EQUAL(SUCCESS, Result(tree.Open(board.start, SizeOf(board))));
            CHECK_TRUE(tree.Root(root));
            CHECK(CheckPhandlesBelow(tree, root) > 0);
        }
    }

    TEST(DeviceTreePhandleTests, ThePi5WiFiControllersClockIsTwoHundredMegahertz)
    {
        for (uint32_t index = 2; index < 4; index++)
        {
            const BoardTree *board = &BOARD_TREES[index];
            DeviceTree tree;
            DeviceTreeNode controller, clock;
            uint32_t phandle = 0;
            uint32_t hz = 0;

            CHECK_EQUAL(SUCCESS, Result(tree.Open(board->start, SizeOf(*board))));
            CHECK_TRUE(tree.FindNode("/axi/mmc@1100000", controller));
            CHECK_TRUE(tree.ReadU32(controller, "clocks", phandle));
            CHECK_TRUE(tree.FindNodeByPhandle(phandle, clock));
            STRCMP_EQUAL("clk-emmc2", tree.NodeName(clock));
            CHECK_TRUE(tree.ReadU32(clock, "clock-frequency", hz));
            CHECK_EQUAL(200000000u, hz);
        }
    }

    TEST(DeviceTreePhandleTests, ReservedAndUnusedPhandlesFindNothing)
    {
        DeviceTree tree;
        DeviceTree unopened;
        DeviceTreeNode node;

        CHECK_EQUAL(SUCCESS, Result(tree.Open(test_dtb_rpi5, SizeOf(BOARD_TREES[2]))));
        CHECK_FALSE(tree.FindNodeByPhandle(0, node));
        CHECK_FALSE(tree.FindNodeByPhandle(0xFFFFFFFF, node));
        CHECK_FALSE(tree.FindNodeByPhandle(0x7FFFFFFF, node));
        CHECK_FALSE(unopened.FindNodeByPhandle(8, node));
    }
} // namespace

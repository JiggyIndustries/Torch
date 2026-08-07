#include "BTQuizFactory.h"

#include "Companion.h"
#include "factories/banjo/BanjoDialogShared.h"
#include "factories/banjo/BanjoText.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"

namespace BT64 {

namespace {

// Tooie reuses the dialog header for quiz questions.
constexpr uint8_t kHeader[3] = { 0x01, 0x03, 0x00 };

// The entry IDs the quiz code looks for. ch/quiz.c and ch/digger/boss.c show strings
// 0xA to 0xC of the table as the options, which gldbstring_entrypoint_1 finds as IDs
// 0x8A to 0x8C. ch/quiz.c and gcnewoption_entrypoint_3 scan for 0x8D, the entry naming
// the right one, and ch/quiz.c scans a picture question for 0x8E.
constexpr int kOptionCount = 3;
constexpr uint8_t kOptionId = 0x8A;
constexpr uint8_t kAnswerId = 0x8D;
constexpr uint8_t kPictureId = 0x8E;

} // namespace

ExportResult BTQuizCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw, std::string& entryName,
                                        YAML::Node& node, std::string* replacement) {
    const auto offset = GetSafeNode<uint32_t>(node, "offset");
    const auto quiz = std::static_pointer_cast<BTQuizData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);

    write << "u8 " << symbol << "[] = {\n";
    write << fourSpaceTab << "0x01, 0x03, 0x00,\n";
    write << fourSpaceTab << "/* Question */\n";
    Banjo::WriteDialogStringArray(write, quiz->mText);
    write << fourSpaceTab << "/* Options */\n";
    Banjo::WriteDialogStringArray(write, quiz->mOptions);
    write << fourSpaceTab << "/* Answer */\n";
    Banjo::WriteDialogStringArray(write, { quiz->mAnswer });
    if (!quiz->mPicture.empty()) {
        write << fourSpaceTab << "/* Picture */\n";
        Banjo::WriteDialogStringArray(write, quiz->mPicture);
    }
    write << "};\n\n";

    return offset;
}

ExportResult BTQuizBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw, std::string& entryName,
                                          YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto quiz = std::static_pointer_cast<BTQuizData>(raw);

    WriteHeader(writer, Torch::ResourceType::BTQuizQuestion, 0);

    Banjo::WriteDialogStrings(writer, quiz->mText);
    Banjo::WriteDialogStrings(writer, quiz->mOptions);
    Banjo::WriteDialogStrings(writer, { quiz->mAnswer });
    Banjo::WriteDialogStrings(writer, quiz->mPicture);

    writer.Finish(write);
    return std::nullopt;
}

ExportResult BTQuizModdingExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                           std::string& entryName, YAML::Node& node, std::string* replacement) {
    const auto quiz = std::static_pointer_cast<BTQuizData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);

    *replacement += ".yaml";

    YAML::Emitter out;
    out << YAML::BeginMap;
    out << YAML::Key << symbol;
    out << YAML::Value;
    out.SetIndent(2);

    out << YAML::BeginMap;
    out << YAML::Key << "Text";
    out << YAML::Value;
    Banjo::EmitDialogStringSeq(out, quiz->mText);
    out << YAML::Key << "Options";
    out << YAML::Value;
    Banjo::EmitDialogStringSeq(out, quiz->mOptions);
    out << YAML::Key << "Answer";
    out << YAML::Value;
    Banjo::EmitDialogStringSeq(out, { quiz->mAnswer });
    if (!quiz->mPicture.empty()) {
        out << YAML::Key << "Picture";
        out << YAML::Value;
        Banjo::EmitDialogStringSeq(out, quiz->mPicture);
    }
    out << YAML::EndMap;
    out << YAML::EndMap;

    write.write(out.c_str(), out.size());
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTQuizFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);
    LUS::BinaryReader reader(segment.data, segment.size);
    reader.SetEndianness(Torch::Endianness::Big);
    const auto symbol = GetSafeNode<std::string>(node, "symbol");

    for (const uint8_t expected : kHeader) {
        if (reader.ReadUByte() != expected) {
            SPDLOG_ERROR("[BT64] QuizQuestion {}: not a 01 03 00 dialog block", symbol);
            return std::nullopt;
        }
    }

    // A string table entry is ID, length, bytes: no ID is followed by a parameter byte.
    const int count = reader.ReadUByte();
    const auto entries = Banjo::ReadDialogStrings(reader, count, symbol, "BTQuizQuestion");
    if (static_cast<int>(entries.size()) != count) {
        SPDLOG_ERROR("[BT64] QuizQuestion {}: blob ended before its {} entries", symbol, count);
        return std::nullopt;
    }

    // Each field is the first entry with its ID, which is the one the game's lookup stops at.
    int optionAt[kOptionCount] = { -1, -1, -1 };
    int answerAt = -1;
    int pictureAt = -1;
    std::vector<Banjo::DialogString> text;
    for (int i = 0; i < count; i++) {
        const uint8_t id = entries[i].cmd;
        if (id >= kOptionId && id < kOptionId + kOptionCount && optionAt[id - kOptionId] < 0) {
            optionAt[id - kOptionId] = i;
        } else if (id == kAnswerId && answerAt < 0) {
            answerAt = i;
        } else if (id == kPictureId && pictureAt < 0) {
            pictureAt = i;
        } else {
            text.push_back(entries[i]);
        }
    }

    bool found = answerAt >= 0;
    for (const int at : optionAt) {
        found = found && at >= 0;
    }
    if (!found) {
        SPDLOG_ERROR("[BT64] QuizQuestion {}: no entry for each option (0x8A to 0x8C) and the answer (0x8D)", symbol);
        return std::nullopt;
    }

    // The resource holds the question, the options, the answer and then the 0x8E entry.
    // Every question in the ROM ends its table with the last three in that order.
    const int answerSlot = count - (pictureAt < 0 ? 1 : 2);
    bool inOrder = answerAt == answerSlot && (pictureAt < 0 || pictureAt == count - 1);
    for (int i = 0; i < kOptionCount; i++) {
        inOrder = inOrder && optionAt[i] == answerSlot - kOptionCount + i;
    }
    if (!inOrder) {
        SPDLOG_WARN("[BT64] QuizQuestion {}: options, answer and 0x8E entry do not end the table in that order",
                    symbol);
    }

    std::vector<Banjo::DialogString> options;
    for (const int at : optionAt) {
        options.push_back(entries[at]);
    }
    std::vector<Banjo::DialogString> picture;
    if (pictureAt >= 0) {
        picture.push_back(entries[pictureAt]);
    }

    return std::make_shared<BTQuizData>(std::move(text), std::move(options), entries[answerAt], std::move(picture));
}

std::optional<std::shared_ptr<IParsedData>> BTQuizFactory::parse_modding(std::vector<uint8_t>& buffer,
                                                                        YAML::Node& node) {
    const YAML::Node info = Banjo::YamlEntry(buffer, GetSafeNode<std::string>(node, "symbol"));

    auto text = Banjo::ReadModdingDialogSeq(info["Text"]);
    auto options = Banjo::ReadModdingDialogSeq(info["Options"]);
    auto answer = Banjo::ReadModdingDialogSeq(info["Answer"]);
    std::vector<Banjo::DialogString> picture;
    if (info["Picture"]) {
        picture = Banjo::ReadModdingDialogSeq(info["Picture"]);
    }

    if (options.size() != kOptionCount) {
        throw std::runtime_error("BT64 QuizQuestion: requires exactly 3 options");
    }
    if (answer.size() != 1) {
        throw std::runtime_error("BT64 QuizQuestion: requires exactly 1 answer entry");
    }
    if (picture.size() > 1) {
        throw std::runtime_error("BT64 QuizQuestion: takes at most 1 picture entry");
    }

    return std::make_shared<BTQuizData>(std::move(text), std::move(options), std::move(answer[0]), std::move(picture));
}

} // namespace BT64

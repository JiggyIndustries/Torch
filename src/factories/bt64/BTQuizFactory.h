#pragma once

#include "factories/banjo/BanjoDialogFactory.h"
#include "factories/banjo/BanjoHeaderExporter.h"
#include <factories/BaseFactory.h>
#include <vector>

namespace BT64 {

/**
 * A quiz question, for the Tower of Tragedy (ch/quiz.c) or the quiz in ch/digger/boss.c.
 *
 * Where Kazooie gave quiz questions a `01 01 02 05 00` header, Tooie stores
 * them as an ordinary `01 03 00` string table and tells them apart by asset ID. The
 * game finds an entry by its ID byte (gldbstring_entrypoint_1): 0x80 is the question,
 * 0x8A to 0x8C the three answer options, and 0x8D a one-character entry holding the
 * 1-based index of the correct option. A picture question also has a 0x8E entry,
 * `F<map>,<number>`: ch/quiz.c passes both numbers to _suquiz_entrypoint_24, which
 * gives the first to glcutDll as its map and keeps the second.
 */
class BTQuizData : public IParsedData {
  public:
    std::vector<Banjo::DialogString> mText; // 0x80, and any entry no lookup above takes
    std::vector<Banjo::DialogString> mOptions;
    Banjo::DialogString mAnswer;
    std::vector<Banjo::DialogString> mPicture; // the 0x8E entry, empty without one

    BTQuizData(std::vector<Banjo::DialogString> text, std::vector<Banjo::DialogString> options,
               Banjo::DialogString answer, std::vector<Banjo::DialogString> picture)
        : mText(std::move(text)), mOptions(std::move(options)), mAnswer(std::move(answer)),
          mPicture(std::move(picture)) {
    }
};

class BTQuizBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTQuizCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTQuizModdingExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTQuizFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    std::optional<std::shared_ptr<IParsedData>> parse_modding(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTQuizCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTQuizBinaryExporter) REGISTER(Modding, BTQuizModdingExporter) };
    }
    bool SupportModdedAssets() override {
        return true;
    }
};

} // namespace BT64

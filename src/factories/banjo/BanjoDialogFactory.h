#pragma once

#include <factories/BaseFactory.h>
#include "BanjoHeaderExporter.h"
#include <algorithm>
#include <vector>

namespace Banjo {

typedef struct DialogString {
    uint8_t cmd;
    std::string str;
    // Tooie's cmd 0x03 carries one parameter byte between the command and the
    // length. Kazooie never emits that command, so its entries leave this clear.
    bool hasParam = false;
    uint8_t param = 0;
} DialogString;

// Commands that take a parameter byte before the length. Empty for Kazooie.
using DialogParamCmds = std::vector<uint8_t>;

inline bool TakesParam(const DialogParamCmds& paramCmds, uint8_t cmd) {
    return std::find(paramCmds.begin(), paramCmds.end(), cmd) != paramCmds.end();
}

// One language's dialog: the bottom text box plus the top one.
typedef struct DialogLang {
    std::vector<DialogString> bottom;
    std::vector<DialogString> top;
} DialogLang;

class DialogData : public IParsedData {
  public:
    // Always set. English on PAL/JP, the lone language on US.
    std::vector<DialogString> mBottom;
    std::vector<DialogString> mTop;

    // PAL only: index 0=French, 1=German
    std::vector<DialogLang> mExtraLangs;

    DialogData(std::vector<DialogString> bottom, std::vector<DialogString> top)
        : mBottom(std::move(bottom)), mTop(std::move(top)) {
    }

    DialogData(std::vector<DialogString> bottom, std::vector<DialogString> top, std::vector<DialogLang> extraLangs)
        : mBottom(std::move(bottom)), mTop(std::move(top)), mExtraLangs(std::move(extraLangs)) {
    }
};

class DialogBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class DialogCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class DialogModdingExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class DialogFactory : public BaseFactory {
  public:
    // Kazooie by default; Tooie passes { 0x03 } for its parameterized command.
    explicit DialogFactory(DialogParamCmds paramCmds = {}) : mParamCmds(std::move(paramCmds)) {
    }

    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    std::optional<std::shared_ptr<IParsedData>> parse_modding(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, DialogCodeExporter) REGISTER(Header, BanjoHeaderExporter)
                     REGISTER(Binary, DialogBinaryExporter) REGISTER(Modding, DialogModdingExporter) };
    }
    bool SupportModdedAssets() override {
        return true;
    }

  private:
    DialogParamCmds mParamCmds;
};
} // namespace Banjo

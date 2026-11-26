// ======================================================================
/*!
 * \brief JSON tools
 */
//======================================================================

#pragma once
#include <json/json.h>
#include <ctime>
#include <map>
#include <string>

namespace SmartMet
{
namespace Plugin
{
namespace CrossSection
{
class FileCache;

namespace JSON
{
// expand includes in the Json ("json:file/name.json"), optionally collecting the
// modification times of the included files
void expand(Json::Value& theJson,
            const std::string& theRootPath,
            const std::string& thePath,
            const FileCache& theFileCache,
            std::map<std::string, std::time_t>* theFiles = nullptr);

// expand references in the Json ("path:name1.name2[0].parameter")
void dereference(Json::Value& theJson);
}  // namespace JSON

}  // namespace CrossSection
}  // namespace Plugin
}  // namespace SmartMet

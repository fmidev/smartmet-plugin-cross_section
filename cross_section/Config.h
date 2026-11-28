// ======================================================================
/*!
 * \brief Configuration file API
 */
// ======================================================================

#pragma once

#include <libconfig.h++>
#include <cstddef>
#include <string>

namespace SmartMet
{
namespace Plugin
{
namespace CrossSection
{
class Config
{
 public:
  explicit Config(const std::string& configfile);
  ~Config() = default;
  Config() = delete;
  Config(const Config& other) = delete;
  Config& operator=(const Config& other) = delete;
  Config(Config&& other) = delete;
  Config& operator=(Config&& other) = delete;

  const std::string& defaultUrl() const;
  const std::string& defaultTemplate() const;
  const std::string& defaultCustomer() const;
  const std::string& defaultTimeZone() const;
  std::size_t maxTimes() const;  // 0 = unlimited

  const std::string& templateDirectory() const;
  const std::string& rootDirectory() const;

 private:
  libconfig::Config itsConfig;
  std::string itsDefaultUrl;
  std::string itsDefaultTemplate;
  std::string itsDefaultCustomer;
  std::string itsDefaultTimeZone;
  std::size_t itsMaxTimes = 100;

  std::string itsTemplateDirectory;
  std::string itsRootDirectory;

};  // class Config

}  // namespace CrossSection
}  // namespace Plugin
}  // namespace SmartMet

// ======================================================================

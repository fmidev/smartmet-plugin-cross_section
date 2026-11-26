// ======================================================================
/*!
 * \brief SmartMet CrossSection plugin implementation
 */
// ======================================================================

#include "Plugin.h"
#include "Json.h"
#include "Product.h"
#include "Query.h"
#include "State.h"
#include <boost/algorithm/string.hpp>
#include <boost/timer/timer.hpp>
#include <ctpp2/CDT.hpp>
#include <engines/contour/Engine.h>
#include <engines/geonames/Engine.h>
#include <engines/grid/Engine.h>
#include <engines/querydata/Engine.h>
#include <engines/querydata/Q.h>
#include <json/json.h>
#include <macgyver/AnsiEscapeCodes.h>
#include <macgyver/Cancellation.h>
#include <macgyver/DateTime.h>
#include <macgyver/Exception.h>
#include <macgyver/FileSystem.h>
#include <macgyver/TemplateFormatter.h>
#include <macgyver/TimeFormatter.h>
#include <macgyver/TimeZones.h>
#include <spine/Convenience.h>
#include <spine/HTTP.h>
#include <spine/HostInfo.h>
#include <spine/Location.h>
#include <spine/Reactor.h>
#include <spine/SmartMet.h>
#include <timeseries/TimeSeriesGenerator.h>
#include <timeseries/TimeSeriesGeneratorOptions.h>
#include <filesystem>
#include <iostream>
#include <optional>
#include <utility>

namespace
{
// ----------------------------------------------------------------------
/*!
 * \brief Validate name for inclusion
 *
 * A valid name does not lead upwards in a path if inserted into
 * a path. If the name looks valid, we return it so that we do not
 * have to use if statements when this check is done. If the name
 * does not look valid, we throw.
 */
// ----------------------------------------------------------------------

void check_attack(const std::string &theName)
{
  if (theName.find("./") == std::string::npos)
    return;

  throw Fmi::Exception(
      BCP, "Attack IRI detected, relative paths upwards are not safe: '" + theName + "'");
}

// ----------------------------------------------------------------------
/*!
 * \brief Validate a path component (customer or product name)
 *
 * These values are supplied by the client and are used verbatim to build
 * filesystem paths under the configured root directory. To prevent path
 * traversal (e.g. "../../etc/passwd") and cross-customer configuration
 * disclosure we accept only a strict allowlist of characters and reject
 * anything else.
 */
// ----------------------------------------------------------------------

void validate_name(const std::string &theName, const std::string &theWhat)
{
  if (theName.empty())
    throw Fmi::Exception(BCP, "Empty " + theWhat + " name is not allowed");

  for (const char ch : theName)
  {
    const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
    if (!ok)
      throw Fmi::Exception(BCP,
                           "Invalid character in " + theWhat +
                               " name, only [A-Za-z0-9_-] are allowed: '" + theName + "'");
  }
}

}  // namespace

namespace SmartMet
{
namespace Plugin
{
namespace CrossSection
{
// ----------------------------------------------------------------------
/*!
 * \brief Perform a CSection query
 */
// ----------------------------------------------------------------------

std::string Plugin::query(const SmartMet::Spine::Reactor& /* theReactor */,
                          const SmartMet::Spine::HTTP::Request &theRequest,
                          const SmartMet::Spine::HTTP::Response& /* theResponse */)
{
  try
  {
    // Establish debugging related variables

    bool print_hash = SmartMet::Spine::optional_bool(theRequest.getParameter("hash"), false);

    bool print_json = SmartMet::Spine::optional_bool(theRequest.getParameter("json"), false);

    // Generate the query variables

    Query q;
    q.timer = SmartMet::Spine::optional_bool(theRequest.getParameter("timer"), false);

    q.customer = SmartMet::Spine::optional_string(theRequest.getParameter("customer"),
                                                  itsConfig.defaultCustomer());

    q.producer = SmartMet::Spine::required_string(
        theRequest.getParameter("producer"), "Product configuration option 'producer' not given");

    q.zproducer =
        SmartMet::Spine::optional_string(theRequest.getParameter("zproducer"), q.producer);
    q.source = SmartMet::Spine::optional_string(theRequest.getParameter("source"), "querydata");

    q.steps = SmartMet::Spine::required_unsigned_long(
        theRequest.getParameter("steps"),
        "Configuration option 'steps' must be given to determine "
        "how many parts the isocircle is divided into");

    q.timezone = SmartMet::Spine::optional_string(theRequest.getParameter("timezone"),
                                                  itsConfig.defaultTimeZone());
    if (!boost::iequals(q.timezone, "utc") && !itsGeoEngine->getTimeZones().is_region(q.timezone))
      throw Fmi::Exception(BCP, "Unknown time zone '" + q.timezone + "'");

    // We require exactly two locations

    SmartMet::Engine::Geonames::LocationOptions loptions = itsGeoEngine->parseLocations(theRequest);

    if (loptions.size() != 2)
      throw Fmi::Exception(BCP, "Exactly two locations are required for a cross-section");

    const auto &locs = loptions.locations();
    q.longitude1 = locs.front().loc->longitude;
    q.latitude1 = locs.front().loc->latitude;
    q.longitude2 = locs.back().loc->longitude;
    q.latitude2 = locs.back().loc->latitude;

    // State variable

    State state(*this);
    state.query(q);

    // And timeseries options now that state (and querydata) is established

    TimeSeries::TimeSeriesGeneratorOptions toptions = SmartMet::TimeSeries::parseTimes(theRequest);

    if (!q.source || *q.source != "grid")
      toptions.setDataTimes(state.producer()->validTimes(), state.producer()->isClimatology());

    auto tz = itsGeoEngine->getTimeZones().time_zone_from_string(q.timezone);
    const auto maxtimes = itsConfig.maxTimes();
    auto times = TimeSeries::TimeSeriesGenerator::generate(toptions, tz, maxtimes);
    if (maxtimes > 0 && times.size() > maxtimes)
      throw Fmi::Exception(BCP,
                           "Too many time steps (" + std::to_string(times.size()) +
                               "), the maximum is " + std::to_string(maxtimes));

    // Product JSON

    auto product_name = SmartMet::Spine::required_string(
        theRequest.getParameter("product"), "Product configuration option 'product' not given");
    auto product = getProduct(q.customer, product_name, print_json);

    // The template to fill

    auto format_name = SmartMet::Spine::optional_string(theRequest.getParameter("format"),
                                                        itsConfig.defaultTemplate());

    auto tmpl = getTemplate(format_name);

    // Build the response CDT
    CTPP::CDT hash(CTPP::CDT::HASH_VAL);
    {
      std::unique_ptr<boost::timer::auto_cpu_timer> mytimer;
      if (q.timer)
      {
        std::string report = "Product::generate finished in %t sec CPU, %w sec real\n";
        mytimer = std::make_unique<boost::timer::auto_cpu_timer>(2, report);
      }
      product.generate(hash, state, times);
    }

    if (print_hash)
    {
      std::cout << "Generated CDT for " << q.customer << " " << product_name << '\n'
                << hash.RecursiveDump() << '\n';
    }

    std::string output;
    try
    {
      std::string log;
      std::unique_ptr<boost::timer::auto_cpu_timer> mytimer;
      if (q.timer)
      {
        std::string report = "Template processing finished in %t sec CPU, %w sec real\n";
        mytimer.reset(new boost::timer::auto_cpu_timer(2, report));
      }
      tmpl->process(hash, output, log);
    }
    catch (const CTPP::CTPPException & /* ex */)
    {
      throw Fmi::Exception(BCP, "Template processing failed!")
          .addParameter("Product", product_name)
          .addParameter("Format name", format_name);
    }
    catch (...)
    {
      throw Fmi::Exception(BCP, "Template processing failed!")
          .addParameter("Product", product_name)
          .addParameter("Format name", format_name);
    }

    return output;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Get product definition from the plugin cache
 */
// ----------------------------------------------------------------------

Product Plugin::getProduct(const std::string &theCustomer,
                           const std::string &theName,
                           bool theDebugFlag) const
{
  try
  {
    // Both values are used to build filesystem paths, so validate them
    // strictly to prevent path traversal and cross-customer disclosure.
    validate_name(theCustomer, "customer");
    validate_name(theName, "product");

    std::string cache_name = theCustomer + "/" + theName;

    // Try the cache first, unless one of the files of the product has changed
    {
      SmartMet::Spine::ReadLock lock(itsProductCacheMutex);
      auto tmp = itsProductCache.find(cache_name);
      if (tmp != itsProductCache.end())
      {
        bool changed = false;
        for (const auto &file : tmp->second.files)
          changed = changed || (Fmi::last_write_time_or(file.first, -1) != file.second);
        if (!changed)
        {
          ++itsProductCacheHits;
          return tmp->second.product;
        }
      }
    }
    ++itsProductCacheMisses;

    // Establish the path to the JSON file.

    std::string customer_root = (itsConfig.rootDirectory() + "/customers/" + theCustomer);

    std::string product_path = customer_root + "/products/" + theName + ".json";

    // Read the JSON, taking the modification times before reading so that an
    // edit made meanwhile is noticed by the next request

    std::map<std::string, std::time_t> files;
    files[product_path] = Fmi::last_write_time_or(product_path, -1);

    Json::Value json;
    Json::Reader reader;
    std::string json_text = itsFileCache.get(product_path);
    bool json_ok = reader.parse(json_text, json);

    if (!json_ok)
      throw Fmi::Exception(
          BCP, "Failed to parse '" + product_path + "': " + reader.getFormattedErrorMessages());

    // Expand the JSON

    std::string layers_root = customer_root + "/layers/";

    JSON::expand(json, itsConfig.rootDirectory(), layers_root, itsFileCache, &files);

    // Expand paths

    JSON::dereference(json);

    // Debugging

    if (theDebugFlag)
      std::cout << "Expanded " << theName << " JSON:\n" << json << '\n';

    // And initialize the product specs from the JSON

    Product product;
    product.init(json, itsConfig);

    // Cache the result and return it
    {
      SmartMet::Spine::WriteLock lock(itsProductCacheMutex);
      itsProductCache[cache_name] = CachedProduct{product, std::move(files)};
      ++itsProductCacheInserts;
    }

    return product;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Get template from the plugin cache
 */
// ----------------------------------------------------------------------

SharedFormatter Plugin::getTemplate(const std::string &theName) const
{
  try
  {
    check_attack(theName);
    std::string tmpl_path = (itsConfig.templateDirectory() + "/" + theName + ".c2t");

    return itsTemplateFactory.get(tmpl_path);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Get the configuration object - layers need to know defaults
 */
// ----------------------------------------------------------------------

const Config &Plugin::getConfig() const
{
  return itsConfig;
}

// ----------------------------------------------------------------------
/*!
 * \brief Cache statistics
 */
// ----------------------------------------------------------------------

Fmi::Cache::CacheStatistics Plugin::getCacheStats() const
{
  std::size_t size = 0;
  {
    SmartMet::Spine::ReadLock lock(itsProductCacheMutex);
    size = itsProductCache.size();
  }

  Fmi::Cache::CacheStatistics ret;
  ret["CrossSection::product_cache"] = Fmi::Cache::CacheStats(itsProductCacheStartTime,
                                                              0,
                                                              size,
                                                              itsProductCacheInserts,
                                                              itsProductCacheHits,
                                                              itsProductCacheMisses);
  return ret;
}

// ----------------------------------------------------------------------
/*!
 * \brief Main content handler
 */
// ----------------------------------------------------------------------

void Plugin::requestHandler(SmartMet::Spine::Reactor &theReactor,
                            const SmartMet::Spine::HTTP::Request &theRequest,
                            SmartMet::Spine::HTTP::Response &theResponse)
{
  try
  {
    theResponse.setHeader("Access-Control-Allow-Origin", "*");

    using Fmi::DateTime;

    const bool isdebug = SmartMet::Spine::optional_bool(theRequest.getParameter("debug"), false);

    // Default expiration time

    const int expires_seconds = 60;

    // Now

    Fmi::DateTime t_now = Fmi::SecondClock::universal_time();

    try
    {
      std::string response = query(theReactor, theRequest, theResponse);

      theResponse.setStatus(SmartMet::Spine::HTTP::Status::ok);

      // Build cache expiration time info

      Fmi::DateTime t_expires = t_now + Fmi::Seconds(expires_seconds);

      // The headers themselves

      std::shared_ptr<Fmi::TimeFormatter> tformat(Fmi::TimeFormatter::create("http"));

      std::string cachecontrol = "public, max-age=" + std::to_string(expires_seconds);
      std::string expiration = tformat->format(t_expires);
      std::string modification = tformat->format(t_now);

      theResponse.setHeader("Cache-Control", cachecontrol);
      theResponse.setHeader("Expires", expiration);
      theResponse.setHeader("Last-Modified", modification);

      if (response.empty())
      {
        std::cerr << "Warning: Empty input for request " << theRequest.getQueryString() << " from "
                  << theRequest.getClientIP() << '\n';
      }
      else
      {
        theResponse.setContent(response);
        theResponse.setHeader("Content-type", "application/json; charset=UTF-8");
#ifdef MYDEBUG
        std::cout << "Output:\n" << response << '\n';
#endif
      }
    }

    catch (...)
    {
      Fmi::rethrow_if_cancelled();
      Fmi::Exception exception(BCP, "Request processing exception!", nullptr);
      exception.addParameter("URI", theRequest.getURI());
      exception.addParameter("ClientIP", theRequest.getClientIP());
      exception.addParameter("HostName", Spine::HostInfo::getHostName(theRequest.getClientIP()));
      exception.printError();

      if (isdebug)
      {
        std::string msg = exception.getHtmlStackTrace();
        theResponse.setContent(msg);
        theResponse.setStatus(SmartMet::Spine::HTTP::Status::ok);
      }
      else
      {
        theResponse.setStatus(SmartMet::Spine::HTTP::Status::service_unavailable);
      }
      // Remove newlines, make sure length is reasonable
      std::string msg = exception.what();
      boost::algorithm::replace_all(msg, "\n", " ");
      if (msg.size() > 100)
        msg.resize(100);
      theResponse.setHeader("X-CSection-Error", msg);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Plugin constructor
 */
// ----------------------------------------------------------------------

Plugin::Plugin(SmartMet::Spine::Reactor *theReactor, const char *theConfig)
    : itsModuleName("CrossSection"), itsConfig(theConfig), itsReactor(theReactor)
{
  try
  {
    if (theReactor->getRequiredAPIVersion() != SMARTMET_API_VERSION)
    {
      std::cerr << ANSI_BOLD_ON << ANSI_FG_RED
                << "*** CrossSection Plugin and Server API version mismatch ***" << ANSI_FG_DEFAULT
                << ANSI_BOLD_OFF << '\n';
      return;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Initialize
 */
// ----------------------------------------------------------------------

void Plugin::init()
{
  using namespace boost::placeholders;

  try
  {
    /* QEngine */

    itsQEngine = itsReactor->getEngine<SmartMet::Engine::Querydata::Engine>("Querydata", nullptr);

    /* GridEngine */
    itsGridEngine = itsReactor->getEngine<SmartMet::Engine::Grid::Engine>("grid", nullptr);

    /* Contour */
    itsContourEngine = itsReactor->getEngine<SmartMet::Engine::Contour::Engine>("Contour", nullptr);

    /* GeoEngine */
    itsGeoEngine = itsReactor->getEngine<SmartMet::Engine::Geonames::Engine>("Geonames", nullptr);

    /* Register handler */

    if (!itsReactor->addContentHandler(
            this,
            Spine::Reactor::HandlerOptions(itsConfig.defaultUrl()),
            [this](Spine::Reactor &theReactor,
                   const Spine::HTTP::Request &theRequest,
                   Spine::HTTP::Response &theResponse)
            { callRequestHandler(theReactor, theRequest, theResponse); }))
      throw Fmi::Exception(BCP, "Failed to register CSection content handler");
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Shutdown the plugin
 */
// ----------------------------------------------------------------------

void Plugin::shutdown()
{
  std::cout << "  -- Shutdown requested (csection)\n";
}

// ----------------------------------------------------------------------
/*!
 * \brief Return the plugin name
 */
// ----------------------------------------------------------------------

const std::string &Plugin::getPluginName() const
{
  return itsModuleName;
}
// ----------------------------------------------------------------------
/*!
 * \brief Return the required version
 */
// ----------------------------------------------------------------------

int Plugin::getRequiredAPIVersion() const
{
  return SMARTMET_API_VERSION;
}

}  // namespace CrossSection
}  // namespace Plugin
}  // namespace SmartMet

/*
 * Server knows us through the 'SmartMetPlugin' virtual interface, which
 * the 'Plugin' class implements.
 */

extern "C" SmartMetPlugin *create(SmartMet::Spine::Reactor *them, const char *config)
{
  return new SmartMet::Plugin::CrossSection::Plugin(them, config);
}

extern "C" void destroy(SmartMetPlugin *us)
{
  // This will call 'Plugin::~Plugin()' since the destructor is virtual
  delete us;
}

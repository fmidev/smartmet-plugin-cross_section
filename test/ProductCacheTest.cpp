// ======================================================================
/*!
 * \brief Tests of the product cache of the plugin
 *
 * The plugin test runner cannot show what happens between requests, so this
 * runs the plugin in its own reactor: a product asked for twice must be taken
 * from the cache the second time, and an edit to the product file or to a file
 * it includes must be used by the next request.
 *
 * The test product is written under csection/customers/cachetest and removed
 * when the test is done.
 */
// ======================================================================

#include <boost/algorithm/string/replace.hpp>
#include <macgyver/CacheStats.h>
#include <macgyver/Exception.h>
#include <macgyver/StaticCleanup.h>
#include <spine/HTTP.h>
#include <spine/HandlerView.h>
#include <spine/Options.h>
#include <spine/Reactor.h>
#include <chrono>
#include <clocale>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace SmartMet;

namespace
{
const char* const handler = "/csection";
const char* const cache_name = "CrossSection::product_cache";

const fs::path customer_dir = "csection/customers/cachetest";
const fs::path product_file = customer_dir / "products/cachetest.json";
const fs::path isoband_file = customer_dir / "layers/isobands/cachetest.json";
const fs::path isoline_file = customer_dir / "layers/isolines/cachetest.json";

int failures = 0;

void check(bool ok, const std::string& what)
{
  std::cout << what << " ... " << (ok ? "OK" : "FAILED") << std::endl;
  if (!ok)
    ++failures;
}

std::string read_file(const fs::path& path)
{
  std::ifstream in(path);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Write a file and move its modification time forward, since the change has to
// be seen even when it happens within the same second as the previous one
void write_file(const fs::path& path, const std::string& text, int age_offset)
{
  fs::create_directories(path.parent_path());
  {
    std::ofstream out(path);
    out << text;
  }
  fs::last_write_time(path, fs::file_time_type::clock::now() + std::chrono::seconds(age_offset));
}

void write_product(int age_offset, bool with_isolines)
{
  write_file(
      isoband_file, read_file("csection/customers/test/layers/isobands/salinity.json"), age_offset);

  std::string json =
      "{\"layers\": [{\"layer_type\": \"isoband\", \"parameter\": \"Salinity\", "
      "\"isobands\": \"json:isobands/cachetest.json\"}";
  if (with_isolines)
    json +=
        ", {\"layer_type\": \"isoline\", \"parameter\": \"Salinity\", "
        "\"isolines\": \"json:isolines/cachetest.json\"}";
  json += "]}\n";
  write_file(product_file, json, age_offset);
}

void write_isolines(int age_offset, const std::string& lowest_class)
{
  std::string json = read_file("csection/customers/test/layers/isolines/salinity.json");
  boost::algorithm::replace_all(json, "\"Salinity_4\"", "\"" + lowest_class + "\"");
  write_file(isoline_file, json, age_offset);
}

std::string request(Spine::Reactor& reactor)
{
  const std::string text =
      std::string("GET ") + handler +
      "?customer=cachetest&product=cachetest&producer=hbm&starttime=201407280100&timezone=UTC"
      "&timesteps=1&steps=5&places=Helsinki,Tallinna HTTP/1.0\r\n\r\n";

  auto parsed = Spine::HTTP::parseRequest(text);
  if (parsed.first != Spine::HTTP::ParsingStatus::COMPLETE)
    throw Fmi::Exception(BCP, "Failed to parse the test request");
  auto& req = *parsed.second;
  req.setClientIP("127.0.0.1");

  auto* view = reactor.getHandlerView(req);
  if (view == nullptr)
    throw Fmi::Exception(BCP, std::string("No handler for ") + handler);

  Spine::HTTP::Response response;
  view->handle(reactor, req, response);
  if (response.getStatus() != Spine::HTTP::Status::ok)
    return "status " + std::to_string(static_cast<int>(response.getStatus())) + ": " +
           response.getContent();
  return response.getContent();
}

Fmi::Cache::CacheStats stats(const Spine::Reactor& reactor)
{
  const auto all = reactor.getCacheStats();
  const auto pos = all.find(cache_name);
  if (pos == all.end())
    return {};
  return pos->second;
}

bool has_stats(const Spine::Reactor& reactor)
{
  return reactor.getCacheStats().count(cache_name) > 0;
}

void run_tests(Spine::Reactor& reactor)
{
  write_isolines(-100, "Salinity_4");
  write_product(-100, true);

  const std::string first = request(reactor);
  check(first.find("\"Salinity_4\"") != std::string::npos, "the product is generated");

  const std::string second = request(reactor);
  check(second == first, "the same product gives the same output");
  check(has_stats(reactor), std::string("the plugin reports ") + cache_name);
  check(stats(reactor).hits == 1 && stats(reactor).inserts == 1,
        "the second request for the product is a cache hit (hits " +
            std::to_string(stats(reactor).hits) + ", inserts " +
            std::to_string(stats(reactor).inserts) + ")");

  // An edited include file is used
  write_isolines(-50, "Salinity_four");
  const std::string third = request(reactor);
  check(third.find("\"Salinity_four\"") != std::string::npos &&
            third.find("\"Salinity_4\"") == std::string::npos,
        "an edited include file is used");

  // An edited product file is used
  write_product(-10, false);
  const std::string fourth = request(reactor);
  check(fourth.find("\"isolines\"") == std::string::npos &&
            fourth.find("\"isobands\"") != std::string::npos,
        "an edited product file is used");

  const auto final_stats = stats(reactor);
  check(final_stats.hits == 1 && final_stats.inserts == 3,
        "the edited products were not taken from the cache (hits " +
            std::to_string(final_stats.hits) + ", inserts " + std::to_string(final_stats.inserts) +
            ")");
}

}  // namespace

int main()
{
  Fmi::StaticCleanup::AtExit cleanup;

  if (std::setlocale(LC_ALL, "en_US.UTF-8") == nullptr)
  {
    std::cerr << "Failed to set locale en_US.UTF-8\n";
    return 1;
  }

  std::cout << "\nProductCacheTest\n================\n";

  try
  {
    Spine::Options options;
    options.configfile = "cnf/reactor.conf";
    options.quiet = true;
    options.defaultlogging = false;
    options.accesslogdir = "/tmp";
    options.port = 0;
    options.parseConfig();

    Spine::Reactor reactor(options);
    reactor.init();

    int timeout = 300;
    while (!reactor.getPluginName(handler) && --timeout >= 0)
      std::this_thread::sleep_for(std::chrono::seconds(1));
    if (timeout < 0)
      throw Fmi::Exception(BCP, "Timed out waiting for the plugin to start");

    try
    {
      run_tests(reactor);
    }
    catch (...)
    {
      fs::remove_all(customer_dir);
      reactor.shutdown();
      throw;
    }

    fs::remove_all(customer_dir);
    reactor.shutdown();
  }
  catch (...)
  {
    std::cout << Fmi::Exception::Trace(BCP, "ProductCacheTest failed") << std::endl;
    return 1;
  }

  std::cout << (failures == 0 ? "All product cache tests passed"
                              : std::to_string(failures) + " product cache tests FAILED")
            << std::endl;
  return failures == 0 ? 0 : 1;
}

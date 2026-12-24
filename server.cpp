// Westaar Medicine Store — C++17 HTTP server (cpp-httplib + nlohmann/json + libpq)
// Serves the website, reads products from data/products.json, stores orders in
// PostgreSQL (DATABASE_URL) and emails every new order (owner + customer) via
// Brevo or Resend.
//
// Config: .env file (project root, key=value lines) sabse pehle padhi jaati hai;
// asli environment variables (Render dashboard) .env ki values ko override karte hain.
//
// Env vars:
//   PORT            (Render sets this)            default 8080
//   DATABASE_URL    Postgres connection string (Render Postgres)
//   DATA_DIR        products.json                 default ./data
//   PUBLIC_DIR      static website folder         default ./public
//   ADMIN_TOKEN     password for /api/admin/* (empty = admin disabled)
//   EMAIL_DRY_RUN   1 = email bhejo nahi, console par print karo (testing)
//   EMAIL_PROVIDER  "brevo" (default) or "resend"
//   Neon Object Storage (bucket) — optional, product images ke liye:
//   AWS_ENDPOINT_URL_S3  https://<branch>.storage.c-N.<region>.aws.neon.tech
//   AWS_REGION           us-east-2 (default)
//   AWS_ACCESS_KEY_ID    Neon credential ka token_id
//   AWS_SECRET_ACCESS_KEY  Neon credential ka s3_secret_access_key
//   BUCKET               bucket name (default "uploads")
//   BUCKET_PUBLIC_URL    optional; default <endpoint>/<bucket>
//   EMAIL_API_KEY   API key from the provider
//   EMAIL_FROM      verified sender email
//   EMAIL_FROM_NAME default "Westaar Medicine Store"
//   ORDER_EMAIL_TO  owner's email (comma separated for more than one)

#include "vendor/httplib.h"
#include "vendor/json.hpp"

#include <libpq-fe.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using json = nlohmann::json;
namespace fs = std::filesystem;

static const char *APP_VERSION = "2.0.0";

// ---------- small helpers ----------

static std::string env_or(const char *name, const std::string &def) {
  const char *v = std::getenv(name);
  return (v && *v) ? std::string(v) : def;
}

static std::string trim(const std::string &s);

// .env file padhta hai: KEY=VALUE lines, # comments. Jo variable pehle se
// environment me set hai use chhod deta hai (env > .env).
static void load_dotenv(const std::string &path) {
  std::ifstream f(path);
  if (!f) return;
  std::string line;
  int count = 0;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    line = trim(line);
    if (line.empty() || line[0] == '#') continue;
    auto pos = line.find('=');
    if (pos == std::string::npos) continue;
    std::string k = trim(line.substr(0, pos));
    std::string v = trim(line.substr(pos + 1));
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') ||
                          (v.front() == '\'' && v.back() == '\'')))
      v = v.substr(1, v.size() - 2);
    if (k.empty()) continue;
    if (std::getenv(k.c_str()) == nullptr) {
      setenv(k.c_str(), v.c_str(), 0);
      count++;
    }
  }
  std::cout << "[config] " << path << " se " << count << " values padhi gayi\n";
}

static std::string trim(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace((unsigned char)s[a])) a++;
  while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
  return s.substr(a, b - a);
}

static std::string now_iso() {
  std::time_t t = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

static std::string date_compact() {
  std::time_t t = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[16];
  std::strftime(buf, sizeof(buf), "%Y%m%d", &tm);
  return buf;
}

static std::string html_escape(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out += c;
    }
  }
  return out;
}

static std::string base64_encode(const std::string &in) {
  static const char *tbl =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 2 < in.size()) {
    unsigned n = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) |
                 (unsigned char)in[i + 2];
    out += tbl[(n >> 18) & 63];
    out += tbl[(n >> 12) & 63];
    out += tbl[(n >> 6) & 63];
    out += tbl[n & 63];
    i += 3;
  }
  if (i + 1 == in.size()) {
    unsigned n = (unsigned char)in[i] << 16;
    out += tbl[(n >> 18) & 63];
    out += tbl[(n >> 12) & 63];
    out += "==";
  } else if (i + 2 == in.size()) {
    unsigned n = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8);
    out += tbl[(n >> 18) & 63];
    out += tbl[(n >> 12) & 63];
    out += tbl[(n >> 6) & 63];
    out += "=";
  }
  return out;
}

static std::string base64_decode(const std::string &in) {
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  std::string out;
  int buf = 0, bits = 0;
  for (char c : in) {
    int v = val(c);
    if (v < 0) continue;
    buf = (buf << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += (char)((buf >> bits) & 0xFF);
    }
  }
  return out;
}

static bool write_file_atomic(const std::string &path, const std::string &data) {
  std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << data;
    if (!f.good()) return false;
  }
  std::error_code ec;
  fs::rename(tmp, path, ec);
  return !ec;
}

static json read_json(const std::string &path, const json &fallback) {
  std::ifstream f(path);
  if (!f) return fallback;
  try {
    json j;
    f >> j;
    return j;
  } catch (...) {
    return fallback;
  }
}

static std::string sanitize_filename(const std::string &name) {
  std::string out;
  for (char c : name) {
    if (std::isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_')
      out += c;
    else
      out += '_';
  }
  if (out.empty()) out = "file";
  if (out.size() > 80) out = out.substr(out.size() - 80);
  return out;
}

static std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return (char)std::tolower(c); });
  return s;
}

// ---------- global state ----------

static std::string g_data_dir = "./data";
static std::string g_public_dir = "./public";
static std::mutex g_products_mu;

static std::string products_path() { return g_data_dir + "/products.json"; }

static json load_products() {
  std::lock_guard<std::mutex> lk(g_products_mu);
  json doc = read_json(products_path(), json{{"products", json::array()}});
  if (!doc.contains("products") || !doc["products"].is_array())
    doc["products"] = json::array();
  return doc;
}

static std::string make_order_id() {
  static std::mutex m;
  static std::mt19937 rng(std::random_device{}());
  std::lock_guard<std::mutex> lk(m);
  std::uniform_int_distribution<int> d(0, 15);
  const char *hex = "0123456789ABCDEF";
  std::string s = "WST-" + date_compact() + "-";
  for (int i = 0; i < 6; i++) s += hex[d(rng)];
  return s;
}

// ---------- PostgreSQL ----------

static PGconn *db_connect(std::string &err) {
  std::string url = env_or("DATABASE_URL", "");
  if (url.empty()) {
    err = "DATABASE_URL set nahi hai";
    return nullptr;
  }
  // Neon jaisi hosted DB par pehla connection thoda late ho sakta hai
  if (url.find("connect_timeout") == std::string::npos) {
    url += (url.find('?') == std::string::npos ? "?" : "&");
    url += "connect_timeout=15";
  }
  PGconn *c = PQconnectdb(url.c_str());
  if (!c || PQstatus(c) != CONNECTION_OK) {
    err = c ? trim(PQerrorMessage(c)) : "connect failed";
    if (c) PQfinish(c);
    return nullptr;
  }
  return c;
}

static PGresult *db_exec(PGconn *c, const char *sql,
                         const std::vector<std::string> &params,
                         std::string &err) {
  std::vector<const char *> vals;
  vals.reserve(params.size());
  for (const auto &p : params) vals.push_back(p.c_str());
  PGresult *r = PQexecParams(c, sql, (int)params.size(), nullptr, vals.data(),
                             nullptr, nullptr, 0);
  if (!r) {
    err = trim(PQerrorMessage(c));
    return nullptr;
  }
  ExecStatusType st = PQresultStatus(r);
  if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK) {
    err = trim(PQresultErrorMessage(r));
    PQclear(r);
    return nullptr;
  }
  return r;
}

static bool db_ensure_schema(std::string &err) {
  PGconn *c = db_connect(err);
  if (!c) return false;
  // Ek-ek statement alag bhejte hain — Neon ke pooled connection par bhi chale.
  const std::vector<std::string> stmts = {
      R"SQL(CREATE TABLE IF NOT EXISTS orders (
        id TEXT PRIMARY KEY,
        created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
        status TEXT NOT NULL DEFAULT 'new',
        status_updated_at TIMESTAMPTZ,
        customer JSONB NOT NULL,
        items JSONB NOT NULL,
        subtotal BIGINT NOT NULL,
        shipping BIGINT NOT NULL DEFAULT 0,
        total BIGINT NOT NULL,
        payment TEXT NOT NULL DEFAULT 'Cash on Delivery',
        notes TEXT NOT NULL DEFAULT '',
        prescription_name TEXT NOT NULL DEFAULT '',
        prescription_type TEXT NOT NULL DEFAULT '',
        prescription BYTEA,
        email_sent BOOLEAN NOT NULL DEFAULT false,
        customer_email_sent BOOLEAN NOT NULL DEFAULT false,
        email_error TEXT NOT NULL DEFAULT ''
      ))SQL",
      "CREATE INDEX IF NOT EXISTS orders_created_idx ON orders (created_at DESC)",
      "CREATE INDEX IF NOT EXISTS orders_phone_idx ON orders ((customer->>'phone'))"};
  bool ok = true;
  for (const auto &st : stmts) {
    PGresult *r = PQexec(c, st.c_str());
    if (!(r && PQresultStatus(r) == PGRES_COMMAND_OK)) {
      ok = false;
      err = r ? trim(PQresultErrorMessage(r)) : trim(PQerrorMessage(c));
    }
    if (r) PQclear(r);
    if (!ok) break;
  }
  PQfinish(c);
  return ok;
}

static std::string pg_field(PGresult *r, int row, int col) {
  if (PQgetisnull(r, row, col)) return "";
  return std::string(PQgetvalue(r, row, col), PQgetlength(r, row, col));
}

static json order_row_to_json(PGresult *r, int i) {
  json o;
  o["id"] = pg_field(r, i, 0);
  o["created_at"] = pg_field(r, i, 1);
  o["status"] = pg_field(r, i, 2);
  o["status_updated_at"] = pg_field(r, i, 3);
  try { o["customer"] = json::parse(pg_field(r, i, 4)); } catch (...) { o["customer"] = json::object(); }
  try { o["items"] = json::parse(pg_field(r, i, 5)); } catch (...) { o["items"] = json::array(); }
  o["subtotal"] = std::atoll(pg_field(r, i, 6).c_str());
  o["shipping"] = std::atoll(pg_field(r, i, 7).c_str());
  o["total"] = std::atoll(pg_field(r, i, 8).c_str());
  o["payment"] = pg_field(r, i, 9);
  o["notes"] = pg_field(r, i, 10);
  o["prescription_name"] = pg_field(r, i, 11);
  o["prescription_size"] = std::atoll(pg_field(r, i, 12).c_str());
  o["email_sent"] = pg_field(r, i, 13) == "t";
  o["customer_email_sent"] = pg_field(r, i, 14) == "t";
  o["email_error"] = pg_field(r, i, 15);
  return o;
}

static bool db_insert_order(const json &order, const std::string &pres_bytes,
                            std::string &err) {
  PGconn *c = db_connect(err);
  if (!c) return false;
  const char *sql =
      "INSERT INTO orders (id, customer, items, subtotal, shipping, total, "
      "notes, prescription_name, prescription_type, prescription) "
      "VALUES ($1, $2::jsonb, $3::jsonb, $4, $5, $6, $7, $8, $9, "
      "decode($10, 'base64'))";
  std::vector<std::string> p = {
      order["id"].get<std::string>(),
      order["customer"].dump(),
      order["items"].dump(),
      std::to_string(order["subtotal"].get<long long>()),
      std::to_string(order["shipping"].get<long long>()),
      std::to_string(order["total"].get<long long>()),
      order.value("notes", ""),
      order["prescription_name"].get<std::string>(),
      order["prescription_type"].get<std::string>(),
      base64_encode(pres_bytes)};
  PGresult *r = db_exec(c, sql, p, err);
  bool ok = r != nullptr;
  if (r) PQclear(r);
  PQfinish(c);
  return ok;
}

static bool db_update_email_flags(const std::string &id, bool owner_sent,
                                  bool customer_sent, const std::string &errmsg,
                                  std::string &err) {
  PGconn *c = db_connect(err);
  if (!c) return false;
  const char *sql =
      "UPDATE orders SET email_sent = $2::boolean, customer_email_sent = "
      "$3::boolean, email_error = $4 WHERE id = $1";
  std::vector<std::string> p = {id, owner_sent ? "true" : "false",
                                customer_sent ? "true" : "false", errmsg};
  PGresult *r = db_exec(c, sql, p, err);
  bool ok = r != nullptr;
  if (r) PQclear(r);
  PQfinish(c);
  return ok;
}

static bool db_update_status(const std::string &id, const std::string &status,
                             std::string &err) {
  PGconn *c = db_connect(err);
  if (!c) return false;
  const char *sql =
      "UPDATE orders SET status = $2, status_updated_at = now() WHERE id = $1";
  PGresult *r = db_exec(c, sql, {id, status}, err);
  bool ok = r && PQcmdTuples(r)[0] != '\0' && std::string(PQcmdTuples(r)) != "0";
  if (r) PQclear(r);
  PQfinish(c);
  return ok;
}

// ---------- email (curl + provider HTTPS API) ----------

struct EmailResult {
  bool sent = false;
  std::string provider;
  std::string error;
};

static std::string curl_cfg_escape(const std::string &v) {
  std::string out;
  for (char c : v) {
    if (c == '\\' || c == '"') out += '\\';
    if (c == '\n' || c == '\r') continue;
    out += c;
  }
  return out;
}

static std::vector<std::string> split_emails(const std::string &raw) {
  std::vector<std::string> out;
  std::stringstream ss(raw);
  std::string item;
  while (std::getline(ss, item, ',')) {
    item = trim(item);
    if (!item.empty()) out.push_back(item);
  }
  return out;
}

// Sends one email (HTML + optional attachment) through Brevo or Resend.
static EmailResult send_mail(const std::vector<std::string> &to_list,
                             const std::string &subject, const std::string &html,
                             const std::string &att_bytes,
                             const std::string &att_name) {
  EmailResult r;
  std::string provider = lower(env_or("EMAIL_PROVIDER", "brevo"));
  r.provider = provider;

  if (env_or("EMAIL_DRY_RUN", "") == "1") {
    std::cout << "[EMAIL DRY RUN] to=" << [&] {
      std::string s;
      for (const auto &t : to_list) s += (s.empty() ? "" : ",") + t;
      return s;
    }() << " | subject=" << subject << std::endl;
    r.sent = true;
    r.provider = "dry-run";
    return r;
  }

  std::string key = env_or("EMAIL_API_KEY", "");
  std::string from = env_or("EMAIL_FROM", "");
  std::string from_name = env_or("EMAIL_FROM_NAME", "Westaar Medicine Store");
  if (key.empty() || from.empty() || to_list.empty()) {
    r.error = "email not configured (EMAIL_API_KEY / EMAIL_FROM / ORDER_EMAIL_TO)";
    return r;
  }

  bool has_att = !att_bytes.empty();
  std::string att_b64 = has_att ? base64_encode(att_bytes) : "";
  std::string att_fname = att_name.empty() ? "prescription" : att_name;

  json payload;
  std::string url;
  std::vector<std::string> headers;

  if (provider == "resend") {
    url = "https://api.resend.com/emails";
    headers.push_back("Authorization: Bearer " + key);
    payload["from"] = from_name + " <" + from + ">";
    payload["to"] = to_list;
    payload["subject"] = subject;
    payload["html"] = html;
    if (has_att)
      payload["attachments"] = json::array(
          {{{"filename", att_fname}, {"content", att_b64}}});
  } else {
    provider = "brevo";
    r.provider = "brevo";
    url = "https://api.brevo.com/v3/smtp/email";
    headers.push_back("api-key: " + key);
    payload["sender"] = {{"name", from_name}, {"email", from}};
    payload["to"] = json::array();
    for (const auto &t : to_list) payload["to"].push_back({{"email", t}});
    payload["subject"] = subject;
    payload["htmlContent"] = html;
    if (has_att)
      payload["attachment"] =
          json::array({{{"content", att_b64}, {"name", att_fname}}});
  }
  headers.push_back("Content-Type: application/json");
  headers.push_back("accept: application/json");

  static std::mutex m;
  std::lock_guard<std::mutex> lk(m);
  std::string tag = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  std::string payload_file = "/tmp/wst_mail_" + tag + ".json";
  std::string cfg_file = "/tmp/wst_mail_" + tag + ".cfg";
  std::string resp_file = "/tmp/wst_mail_" + tag + ".resp";

  if (!write_file_atomic(payload_file, payload.dump())) {
    r.error = "could not write mail payload file";
    return r;
  }

  std::ostringstream cfg;
  cfg << "url = \"" << curl_cfg_escape(url) << "\"\n";
  for (const auto &h : headers)
    cfg << "header = \"" << curl_cfg_escape(h) << "\"\n";
  cfg << "data-binary = \"@" << curl_cfg_escape(payload_file) << "\"\n";
  cfg << "output = \"" << curl_cfg_escape(resp_file) << "\"\n";
  cfg << "silent\nshow-error\nmax-time = 30\n";
  cfg << "write-out = \"%{http_code}\"\n";
  if (!write_file_atomic(cfg_file, cfg.str())) {
    r.error = "could not write curl config";
    return r;
  }

  std::string cmd = "curl -K '" + cfg_file + "' 2>&1";
  std::string out;
  FILE *p = popen(cmd.c_str(), "r");
  if (!p) {
    r.error = "curl start failed";
    return r;
  }
  char buf[512];
  while (fgets(buf, sizeof(buf), p)) out += buf;
  int rc = pclose(p);
  std::string code = trim(out);

  std::string resp_body;
  {
    std::ifstream f(resp_file, std::ios::binary);
    if (f) {
      std::ostringstream ss;
      ss << f.rdbuf();
      resp_body = ss.str();
    }
  }

  bool ok_code = (code == "200" || code == "201" || code == "202");
  if (rc == 0 && ok_code) {
    r.sent = true;
  } else {
    r.error = "HTTP " + (code.empty() ? std::string("?") : code) + " " +
              resp_body.substr(0, 300);
  }
  std::remove(payload_file.c_str());
  std::remove(cfg_file.c_str());
  std::remove(resp_file.c_str());
  return r;
}

static std::string order_items_html(const json &order) {
  std::ostringstream h;
  h << "<table cellpadding=\"6\" cellspacing=\"0\" border=\"1\" "
       "style=\"border-collapse:collapse\"><tr><th>Product</th><th>Size</th>"
       "<th>Qty</th><th>Price</th><th>Line total</th></tr>";
  for (const auto &it : order["items"]) {
    h << "<tr><td>" << html_escape(it.value("name", "")) << "</td><td>"
      << html_escape(it.value("size", "")) << "</td><td>" << it.value("qty", 0)
      << "</td><td>Rs " << it.value("price", 0) << "</td><td>Rs "
      << it.value("line_total", 0) << "</td></tr>";
  }
  h << "</table>";
  h << "<p>Subtotal: Rs " << order.value("subtotal", 0) << "<br>Shipping: Rs "
    << order.value("shipping", 0) << "<br><b>Total (Cash on Delivery): Rs "
    << order.value("total", 0) << "</b></p>";
  return h.str();
}

static std::string owner_email_html(const json &order) {
  const auto &c = order["customer"];
  std::ostringstream h;
  h << "<div style=\"font-family:Arial,Helvetica,sans-serif;max-width:640px\">";
  h << "<h2 style=\"color:#1b5e20\">Naya Order — "
    << html_escape(order["id"].get<std::string>()) << "</h2>";
  h << "<p><b>Date:</b> " << html_escape(order["created_at"].get<std::string>())
    << "<br><b>Payment:</b> Cash on Delivery</p>";
  h << "<h3>Customer</h3><table cellpadding=\"6\" cellspacing=\"0\" border=\"1\" "
       "style=\"border-collapse:collapse\">";
  auto row = [&](const char *k, const std::string &v) {
    h << "<tr><td><b>" << k << "</b></td><td>" << html_escape(v) << "</td></tr>";
  };
  row("Naam", c.value("name", ""));
  row("Phone", c.value("phone", ""));
  row("Email", c.value("email", ""));
  row("Address", c.value("address", ""));
  row("City", c.value("city", ""));
  row("State", c.value("state", ""));
  row("Pincode", c.value("pincode", ""));
  row("Notes", order.value("notes", ""));
  h << "</table><h3>Items</h3>" << order_items_html(order);
  h << "<p><b>Prescription file:</b> "
    << html_escape(order.value("prescription_name", "-"))
    << " (email ke saath attached)</p>";
  h << "<p style=\"color:#666;font-size:12px\">Westaar Medicine Store website se "
       "bheja gaya. Order confirm karne ke liye customer ko phone karein. "
       "Admin: /admin.html</p></div>";
  return h.str();
}

static std::string customer_email_html(const json &order) {
  std::ostringstream h;
  h << "<div style=\"font-family:Arial,Helvetica,sans-serif;max-width:640px\">";
  h << "<h2 style=\"color:#1b5e20\">Dhanyavaad, "
    << html_escape(order["customer"].value("name", "")) << "!</h2>";
  h << "<p>Aapka order humein mil gaya hai. Order ID: <b>"
    << html_escape(order["id"].get<std::string>()) << "</b></p>";
  h << order_items_html(order);
  h << "<p>Hum thodi der me aapko phone karke order confirm karenge. Payment "
       "delivery par cash.</p>";
  h << "<p>Order ka status dekhne ke liye: <a href=\"" << env_or("SITE_URL", "")
    << "/track.html\">track.html</a> par order ID aur apna mobile number daalein.</p>";
  h << "<p style=\"color:#666;font-size:12px\">Westaar Medicine Store · Bihar, "
       "India · Phone/WhatsApp +91 79797 77600</p></div>";
  return h.str();
}

// ---------- Neon Object Storage (S3-compatible bucket, images ke liye) ----------

struct BucketCfg {
  std::string endpoint, region, access, secret, bucket, public_url;
  bool ok() const {
    return !endpoint.empty() && !access.empty() && !secret.empty() && !bucket.empty();
  }
};

static BucketCfg bucket_cfg() {
  BucketCfg b;
  b.endpoint = env_or("AWS_ENDPOINT_URL_S3", env_or("S3_ENDPOINT", ""));
  while (!b.endpoint.empty() && b.endpoint.back() == '/') b.endpoint.pop_back();
  b.region = env_or("AWS_REGION", "us-east-2");
  b.access = env_or("AWS_ACCESS_KEY_ID", "");
  b.secret = env_or("AWS_SECRET_ACCESS_KEY", "");
  b.bucket = env_or("BUCKET", "uploads");
  b.public_url = env_or("BUCKET_PUBLIC_URL", b.endpoint + "/" + b.bucket);
  while (!b.public_url.empty() && b.public_url.back() == '/') b.public_url.pop_back();
  return b;
}

// ---------- SHA-256 + HMAC (AWS SigV4 ke liye) ----------

static uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static std::string sha256_raw(const std::string &data) {
  static const uint32_t K[64] = {
      0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
      0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
      0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
      0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
      0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
      0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
      0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
      0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::string msg = data;
  uint64_t bitlen = (uint64_t)data.size() * 8;
  msg += (char)0x80;
  while (msg.size() % 64 != 56) msg += (char)0;
  for (int i = 7; i >= 0; i--) msg += (char)((bitlen >> (i * 8)) & 0xFF);
  for (size_t off = 0; off < msg.size(); off += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
      w[i] = ((uint32_t)(unsigned char)msg[off + i * 4] << 24) |
             ((uint32_t)(unsigned char)msg[off + i * 4 + 1] << 16) |
             ((uint32_t)(unsigned char)msg[off + i * 4 + 2] << 8) |
             ((uint32_t)(unsigned char)msg[off + i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
      uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      uint32_t ch = (e & f) ^ ((~e) & g);
      uint32_t t1 = hh + S1 + ch + K[i] + w[i];
      uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t t2 = S0 + maj;
      hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  std::string out;
  for (int i = 0; i < 8; i++)
    for (int j = 3; j >= 0; j--) out += (char)((h[i] >> (j * 8)) & 0xFF);
  return out;
}

static std::string to_hex(const std::string &raw) {
  static const char *hexd = "0123456789abcdef";
  std::string out;
  for (unsigned char c : raw) { out += hexd[c >> 4]; out += hexd[c & 15]; }
  return out;
}

static std::string sha256_hex(const std::string &data) { return to_hex(sha256_raw(data)); }

static std::string hmac_sha256_raw(const std::string &key, const std::string &data) {
  unsigned char k[64] = {0};
  if (key.size() > 64) {
    std::string h = sha256_raw(key);
    memcpy(k, h.data(), 32);
  } else {
    memcpy(k, key.data(), key.size());
  }
  std::string ipad(64, '\0'), opad(64, '\0');
  for (int i = 0; i < 64; i++) {
    ipad[i] = (char)(k[i] ^ 0x36);
    opad[i] = (char)(k[i] ^ 0x5c);
  }
  return sha256_raw(opad + sha256_raw(ipad + data));
}

static std::string uri_encode(const std::string &s, bool encode_slash) {
  std::string out;
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~' || (!encode_slash && c == '/')) {
      out += (char)c;
    } else {
      char buf[4];
      snprintf(buf, sizeof(buf), "%%%02X", c);
      out += buf;
    }
  }
  return out;
}

struct AwsAuth {
  std::string authorization, amz_date, payload_hash;
};

// AWS Signature Version 4 khud banate hain (curl ka --aws-sigv4 S3 payload hash
// ke saath match nahi karta, isliye Neon Storage 403 SignatureDoesNotMatch deta tha).
static bool aws_sigv4_headers(const std::string &method, const std::string &url,
                              const std::string &payload_hash, const BucketCfg &b,
                              AwsAuth &out, std::string &err) {
  auto scheme_pos = url.find("://");
  if (scheme_pos == std::string::npos) { err = "bad url"; return false; }
  std::string rest = url.substr(scheme_pos + 3);
  auto slash = rest.find('/');
  std::string host = (slash == std::string::npos) ? rest : rest.substr(0, slash);
  std::string path = (slash == std::string::npos) ? "/" : rest.substr(slash);

  std::time_t t = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char amzdate[32], datestamp[16];
  std::strftime(amzdate, sizeof(amzdate), "%Y%m%dT%H%M%SZ", &tm);
  std::strftime(datestamp, sizeof(datestamp), "%Y%m%d", &tm);

  std::string canonical_uri = uri_encode(path, false);
  std::string canonical_headers = "host:" + host + "\n" +
                                  "x-amz-content-sha256:" + payload_hash + "\n" +
                                  "x-amz-date:" + std::string(amzdate) + "\n";
  std::string signed_headers = "host;x-amz-content-sha256;x-amz-date";
  std::string canonical_request = method + "\n" + canonical_uri + "\n\n" +
                                  canonical_headers + "\n" + signed_headers + "\n" +
                                  payload_hash;
  std::string scope = std::string(datestamp) + "/" + b.region + "/s3/aws4_request";
  std::string string_to_sign = "AWS4-HMAC-SHA256\n" + std::string(amzdate) + "\n" +
                               scope + "\n" + sha256_hex(canonical_request);

  std::string k_date = hmac_sha256_raw("AWS4" + b.secret, datestamp);
  std::string k_region = hmac_sha256_raw(k_date, b.region);
  std::string k_service = hmac_sha256_raw(k_region, "s3");
  std::string k_signing = hmac_sha256_raw(k_service, "aws4_request");
  std::string signature = to_hex(hmac_sha256_raw(k_signing, string_to_sign));

  out.amz_date = amzdate;
  out.payload_hash = payload_hash;
  out.authorization = "AWS4-HMAC-SHA256 Credential=" + b.access + "/" + scope +
                      ", SignedHeaders=" + signed_headers + ", Signature=" + signature;
  return true;
}

// Runs curl with a config file (keeps secrets out of the command line).
static std::string curl_run_cfg(const std::string &cfg_path) {
  std::string cmd = "curl -K '" + cfg_path + "' 2>&1";
  std::string out;
  FILE *p = popen(cmd.c_str(), "r");
  if (!p) return "";
  char buf[256];
  while (fgets(buf, sizeof(buf), p)) out += buf;
  pclose(p);
  return trim(out);
}

static std::string bucket_url(const BucketCfg &b, const std::string &key) {
  return b.endpoint + "/" + b.bucket + "/" + key;
}

static bool bucket_head(const BucketCfg &b, const std::string &key) {
  std::string url = bucket_url(b, key);
  AwsAuth a;
  std::string err;
  if (!aws_sigv4_headers("HEAD", url, sha256_hex(""), b, a, err)) return false;
  std::string tag = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  std::string cfg_file = "/tmp/wst_s3h_" + tag + ".cfg";
  std::ostringstream cfg;
  cfg << "url = \"" << curl_cfg_escape(url) << "\"\n";
  cfg << "head\nsilent\nshow-error\nmax-time = 20\n";
  cfg << "header = \"x-amz-date: " << a.amz_date << "\"\n";
  cfg << "header = \"x-amz-content-sha256: " << a.payload_hash << "\"\n";
  cfg << "header = \"Authorization: " << curl_cfg_escape(a.authorization) << "\"\n";
  cfg << "output = \"/dev/null\"\n";
  cfg << "write-out = \"%{http_code}\"\n";
  if (!write_file_atomic(cfg_file, cfg.str())) return false;
  std::string code = curl_run_cfg(cfg_file);
  std::remove(cfg_file.c_str());
  return code == "200";
}

static bool bucket_put_file(const BucketCfg &b, const std::string &key,
                            const std::string &path, const std::string &ctype,
                            std::string &err) {
  std::string body_in;
  {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "file read nahi hui: " + path; return false; }
    std::ostringstream ss;
    ss << f.rdbuf();
    body_in = ss.str();
  }
  std::string url = bucket_url(b, key);
  AwsAuth a;
  if (!aws_sigv4_headers("PUT", url, sha256_hex(body_in), b, a, err)) return false;

  std::string tag = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  std::string cfg_file = "/tmp/wst_s3p_" + tag + ".cfg";
  std::string resp_file = "/tmp/wst_s3p_" + tag + ".resp";
  std::ostringstream cfg;
  cfg << "url = \"" << curl_cfg_escape(url) << "\"\n";
  cfg << "header = \"Content-Type: " << curl_cfg_escape(ctype) << "\"\n";
  cfg << "header = \"x-amz-date: " << a.amz_date << "\"\n";
  cfg << "header = \"x-amz-content-sha256: " << a.payload_hash << "\"\n";
  cfg << "header = \"Authorization: " << curl_cfg_escape(a.authorization) << "\"\n";
  cfg << "upload-file = \"" << curl_cfg_escape(path) << "\"\n";
  cfg << "silent\nshow-error\nmax-time = 60\n";
  cfg << "output = \"" << curl_cfg_escape(resp_file) << "\"\n";
  cfg << "write-out = \"%{http_code}\"\n";
  if (!write_file_atomic(cfg_file, cfg.str())) {
    err = "could not write s3 config";
    return false;
  }
  std::string code = curl_run_cfg(cfg_file);
  std::string body;
  {
    std::ifstream f(resp_file, std::ios::binary);
    if (f) {
      std::ostringstream ss;
      ss << f.rdbuf();
      body = ss.str();
    }
  }
  std::remove(cfg_file.c_str());
  std::remove(resp_file.c_str());
  bool ok = (code == "200" || code == "201");
  if (!ok) err = "S3 HTTP " + (code.empty() ? std::string("?") : code) + " " + body.substr(0, 200);
  return ok;
}

static std::string content_type_for_ext(const std::string &ext) {
  if (ext == ".svg") return "image/svg+xml";
  if (ext == ".png") return "image/png";
  if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
  if (ext == ".webp") return "image/webp";
  if (ext == ".pdf") return "application/pdf";
  return "application/octet-stream";
}

// public/images/* ko bucket me products/<file> par upload karta hai (jo pehle se hai use chhod deta hai)
static void bucket_sync_images() {
  BucketCfg b = bucket_cfg();
  if (!b.ok()) return;
  std::error_code ec;
  std::string dir = g_public_dir + "/images";
  if (!fs::exists(dir, ec)) return;
  int uploaded = 0, skipped = 0, failed = 0;
  for (const auto &entry : fs::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file()) continue;
    std::string fname = entry.path().filename().string();
    std::string key = "products/" + fname;
    if (bucket_head(b, key)) { skipped++; continue; }
    std::string err;
    if (bucket_put_file(b, key, entry.path().string(),
                        content_type_for_ext(lower(entry.path().extension().string())), err))
      uploaded++;
    else {
      failed++;
      std::cerr << "[bucket] upload failed " << key << ": " << err << "\n";
    }
  }
  std::cout << "[bucket] images sync done: uploaded=" << uploaded
            << " skipped=" << skipped << " failed=" << failed << std::endl;
}

// ---------- validation ----------

static bool valid_phone(const std::string &raw, std::string &normalized) {
  std::string digits;
  for (char c : raw)
    if (std::isdigit((unsigned char)c)) digits += c;
  if (digits.size() == 12 && digits.rfind("91", 0) == 0)
    digits = digits.substr(2);
  if (digits.size() == 11 && digits[0] == '0') digits = digits.substr(1);
  if (digits.size() != 10) return false;
  if (digits[0] < '6') return false;
  normalized = digits;
  return true;
}

static bool valid_pincode(const std::string &s) {
  if (s.size() != 6) return false;
  for (char c : s)
    if (!std::isdigit((unsigned char)c)) return false;
  return true;
}

static bool valid_email(const std::string &s) {
  if (s.empty()) return true;  // optional
  auto at = s.find('@');
  if (at == std::string::npos || at == 0 || at + 2 >= s.size()) return false;
  if (s.find('.', at) == std::string::npos) return false;
  if (s.find(' ') != std::string::npos) return false;
  return true;
}

static void send_json(httplib::Response &res, int status, const json &j) {
  res.status = status;
  res.set_content(j.dump(), "application/json; charset=utf-8");
}

static bool check_admin(const httplib::Request &req, const std::string &token) {
  if (token.empty()) return false;
  std::string t = req.get_header_value("x-admin-token");
  if (t.empty()) t = req.get_param_value("token");
  return t == token;
}

int main() {
  load_dotenv(env_or("DOTENV_PATH", "./.env"));
  g_data_dir = env_or("DATA_DIR", "./data");
  g_public_dir = env_or("PUBLIC_DIR", "./public");
  std::string port_s = env_or("PORT", "8080");
  std::string admin_token = env_or("ADMIN_TOKEN", "");

  if (!fs::exists(products_path())) {
    std::cerr << "[WARN] products.json not found at " << products_path() << "\n";
  }

  // Schema (Render Postgres kabhi-kabhi startup par late hota hai, isliye retry)
  {
    std::string err;
    bool ok = false;
    for (int i = 0; i < 5 && !ok; i++) {
      ok = db_ensure_schema(err);
      if (!ok) std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    if (ok)
      std::cout << "[db] schema ready\n";
    else
      std::cerr << "[WARN] database not ready: " << err << "\n";
  }

  {
    BucketCfg b = bucket_cfg();
    if (b.ok()) {
      std::cout << "[bucket] configured: " << b.public_url << std::endl;
      std::thread([]() { bucket_sync_images(); }).detach();
    } else {
      std::cout << "[bucket] not configured (AWS_ENDPOINT_URL_S3 / AWS_ACCESS_KEY_ID / "
                   "AWS_SECRET_ACCESS_KEY / BUCKET) — local images use hongi" << std::endl;
    }
  }

  httplib::Server svr;
  svr.set_payload_max_length(12 * 1024 * 1024);  // 12 MB (prescription upload)
  svr.set_keep_alive_max_count(50);

  // ----- API -----
  svr.Get("/api/health", [&](const httplib::Request &, httplib::Response &res) {
    std::string err;
    PGconn *c = db_connect(err);
    bool db_ok = c != nullptr;
    if (c) PQfinish(c);
    BucketCfg b = bucket_cfg();
    send_json(res, 200, json{{"ok", true},
                             {"version", APP_VERSION},
                             {"time", now_iso()},
                             {"db", db_ok},
                             {"db_error", db_ok ? "" : err},
                             {"bucket", b.ok() ? b.bucket : ""},
                             {"bucket_public_url", b.ok() ? b.public_url : ""}});
  });

  svr.Get("/api/products", [&](const httplib::Request &, httplib::Response &res) {
    json doc = load_products();
    BucketCfg b = bucket_cfg();
    if (b.ok() && doc.contains("products") && doc["products"].is_array()) {
      for (auto &p : doc["products"]) {
        std::string img = p.value("image", "");
        if (img.empty()) continue;
        std::string base = fs::path(img).filename().string();
        p["image"] = b.public_url + "/products/" + base;
      }
    }
    res.set_header("Cache-Control", "no-store");
    send_json(res, 200, doc);
  });

  // Create order: multipart/form-data
  svr.Post("/api/orders", [&](const httplib::Request &req, httplib::Response &res) {
    auto fail = [&](const std::string &msg) {
      send_json(res, 400, json{{"ok", false}, {"error", msg}});
    };

    if (!req.is_multipart_form_data())
      return fail("Order multipart/form-data me bhejna hoga.");

    auto field = [&](const std::string &k) { return trim(req.form.get_field(k)); };

    std::string name = field("name");
    std::string phone_raw = field("phone");
    std::string email = field("email");
    std::string address = field("address");
    std::string city = field("city");
    std::string state = field("state");
    std::string pincode = field("pincode");
    std::string notes = field("notes");
    std::string items_raw = field("items");
    std::string terms = field("terms");

    if (terms != "1" && lower(terms) != "on" && lower(terms) != "true")
      return fail("Terms & Conditions accept karna zaroori hai.");
    if (name.empty() || name.size() > 120) return fail("Naam zaroori hai.");
    std::string phone;
    if (!valid_phone(phone_raw, phone))
      return fail("Sahi 10-digit mobile number daalein.");
    if (!valid_email(email)) return fail("Email sahi nahi lag raha.");
    if (address.size() < 10 || address.size() > 500)
      return fail("Poora delivery address daalein (kam se kam 10 letters).");
    if (city.empty() || city.size() > 80) return fail("City zaroori hai.");
    if (state.empty() || state.size() > 80) return fail("State zaroori hai.");
    if (!valid_pincode(pincode)) return fail("6-digit pincode daalein.");
    if (notes.size() > 500) return fail("Notes bahut lambe hain.");

    // prescription file
    if (!req.form.has_file("prescription"))
      return fail("Doctor ka prescription upload karna zaroori hai (PDF/JPG/PNG).");
    auto pf = req.form.get_file("prescription");
    if (pf.content.empty()) return fail("Prescription file khali hai.");
    if (pf.content.size() > 8 * 1024 * 1024)
      return fail("Prescription file 8 MB se chhoti honi chahiye.");
    std::string fname = pf.filename.empty() ? "prescription" : pf.filename;
    std::string ext = lower(fs::path(fname).extension().string());
    static const std::vector<std::string> ok_ext = {".pdf", ".jpg", ".jpeg",
                                                    ".png", ".webp", ".heic"};
    if (std::find(ok_ext.begin(), ok_ext.end(), ext) == ok_ext.end())
      return fail("Prescription sirf PDF, JPG, PNG, WEBP ya HEIC me ho sakti hai.");

    // items
    json items_in;
    try {
      items_in = json::parse(items_raw);
    } catch (...) {
      return fail("Items galat format me hain.");
    }
    if (!items_in.is_array() || items_in.empty())
      return fail("Cart khali hai — pehle koi product add karein.");

    json doc = load_products();
    json products = doc["products"];
    std::map<std::string, json> by_id;
    for (const auto &p : products) by_id[p.value("id", "")] = p;

    json items_out = json::array();
    long long subtotal = 0, mrp_total = 0;
    for (const auto &it : items_in) {
      std::string id = it.value("id", "");
      int qty = it.value("qty", 0);
      if (qty < 1 || qty > 50) return fail("Quantity 1 se 50 ke beech honi chahiye.");
      auto found = by_id.find(id);
      if (found == by_id.end()) return fail("Product nahi mila: " + id);
      const json &p = found->second;
      if (p.contains("in_stock") && !p["in_stock"].get<bool>())
        return fail(p.value("name", id) + " abhi stock me nahi hai.");
      long long price = p.value("price", 0);
      long long mrp = p.value("mrp", price);
      long long line = price * qty;
      subtotal += line;
      mrp_total += mrp * qty;
      items_out.push_back({{"id", id},
                           {"name", p.value("name", "")},
                           {"size", p.value("size", "")},
                           {"price", price},
                           {"mrp", mrp},
                           {"qty", qty},
                           {"line_total", line}});
    }

    // shipping (products.json ke "shipping" se)
    long long ship_fee = 60, free_above = 999;
    if (doc.contains("shipping") && doc["shipping"].is_object()) {
      ship_fee = doc["shipping"].value("fee", ship_fee);
      free_above = doc["shipping"].value("free_above", free_above);
    }
    long long shipping = (free_above > 0 && subtotal >= free_above) ? 0 : ship_fee;
    long long total = subtotal + shipping;

    std::string order_id = make_order_id();
    json order = {{"id", order_id},
                  {"created_at", now_iso()},
                  {"status", "new"},
                  {"customer",
                   {{"name", name},
                    {"phone", phone},
                    {"email", email},
                    {"address", address},
                    {"city", city},
                    {"state", state},
                    {"pincode", pincode}}},
                  {"items", items_out},
                  {"subtotal", subtotal},
                  {"shipping", shipping},
                  {"total", total},
                  {"mrp_total", mrp_total},
                  {"notes", notes},
                  {"prescription_name", fname},
                  {"prescription_type", ext}};

    // 1) save in Postgres (prescription bytes bhi DB me)
    std::string db_err;
    if (!db_insert_order(order, pf.content, db_err)) {
      std::cerr << "[order " << order_id << "] db insert failed: " << db_err << "\n";
      return send_json(res, 503,
                       json{{"ok", false},
                            {"error", "Order save nahi ho paya. Thodi der baad try "
                                      "karein ya humein call karein: +91 79797 77600."}});
    }

    // 2) owner email (prescription attached)
    auto to_owner = split_emails(env_or("ORDER_EMAIL_TO", ""));
    EmailResult er_owner =
        send_mail(to_owner,
                  "Naya Order " + order_id + " — " + name,
                  owner_email_html(order), pf.content, fname);

    // 3) customer confirmation email (agar email diya hai)
    EmailResult er_cust;
    if (!email.empty()) {
      er_cust = send_mail({email},
                          "Aapka order mil gaya — " + order_id,
                          customer_email_html(order), "", "");
    } else {
      er_cust.sent = false;
    }

    std::string errmsg = er_owner.sent ? "" : er_owner.error;
    db_update_email_flags(order_id, er_owner.sent, er_cust.sent, errmsg, db_err);
    if (!er_owner.sent)
      std::cerr << "[order " << order_id << "] owner email failed: " << er_owner.error << "\n";

    send_json(res, 200, json{{"ok", true},
                             {"order_id", order_id},
                             {"created_at", order["created_at"]},
                             {"subtotal", subtotal},
                             {"shipping", shipping},
                             {"total", total},
                             {"items", items_out},
                             {"email_sent", er_owner.sent},
                             {"customer_email_sent", er_cust.sent}});
  });

  // Track order: order id + phone (last 10 digits)
  svr.Get("/api/track", [&](const httplib::Request &req, httplib::Response &res) {
    std::string id = trim(req.get_param_value("id"));
    std::string phone_raw = req.get_param_value("phone");
    std::string phone;
    if (id.empty() || !valid_phone(phone_raw, phone))
      return send_json(res, 400, json{{"ok", false},
                                      {"error", "Order ID aur 10-digit mobile number daalein."}});
    std::string err;
    PGconn *c = db_connect(err);
    if (!c)
      return send_json(res, 503, json{{"ok", false}, {"error", "Database se connect nahi hua."}});
    const char *sql =
        "SELECT id, created_at, status, status_updated_at, customer, items, "
        "subtotal, shipping, total, payment, notes, prescription_name, "
        "octet_length(coalesce(prescription, ''::bytea)), email_sent, "
        "customer_email_sent, email_error FROM orders "
        "WHERE upper(id) = upper($1) AND customer->>'phone' = $2 LIMIT 1";
    PGresult *r = db_exec(c, sql, {id, phone}, err);
    if (!r) {
      PQfinish(c);
      return send_json(res, 500, json{{"ok", false}, {"error", "Query fail: " + err}});
    }
    if (PQntuples(r) == 0) {
      PQclear(r);
      PQfinish(c);
      return send_json(res, 404, json{{"ok", false},
                                      {"error", "Is order ID aur phone ka koi order nahi mila."}});
    }
    json o = order_row_to_json(r, 0);
    PQclear(r);
    PQfinish(c);
    // customer ko sirf zaroori cheezein
    json out = {{"id", o["id"]},
                {"created_at", o["created_at"]},
                {"status", o["status"]},
                {"status_updated_at", o["status_updated_at"]},
                {"items", o["items"]},
                {"subtotal", o["subtotal"]},
                {"shipping", o["shipping"]},
                {"total", o["total"]},
                {"payment", o["payment"]},
                {"customer", {{"name", o["customer"].value("name", "")},
                              {"phone", o["customer"].value("phone", "")},
                              {"city", o["customer"].value("city", "")},
                              {"state", o["customer"].value("state", "")}}}};
    send_json(res, 200, json{{"ok", true}, {"order", out}});
  });

  // Admin: list orders
  svr.Get("/api/admin/orders", [&](const httplib::Request &req, httplib::Response &res) {
    if (admin_token.empty())
      return send_json(res, 503, json{{"ok", false}, {"error", "ADMIN_TOKEN set nahi hai."}});
    if (!check_admin(req, admin_token))
      return send_json(res, 401, json{{"ok", false}, {"error", "Galat token."}});
    std::string err;
    PGconn *c = db_connect(err);
    if (!c)
      return send_json(res, 503, json{{"ok", false}, {"error", "Database connect nahi hua: " + err}});
    const char *sql =
        "SELECT id, created_at, status, status_updated_at, customer, items, "
        "subtotal, shipping, total, payment, notes, prescription_name, "
        "octet_length(coalesce(prescription, ''::bytea)), email_sent, "
        "customer_email_sent, email_error FROM orders "
        "ORDER BY created_at DESC LIMIT 500";
    PGresult *r = db_exec(c, sql, {}, err);
    if (!r) {
      PQfinish(c);
      return send_json(res, 500, json{{"ok", false}, {"error", "Query fail: " + err}});
    }
    json arr = json::array();
    for (int i = 0; i < PQntuples(r); i++) arr.push_back(order_row_to_json(r, i));
    PQclear(r);
    PQfinish(c);
    send_json(res, 200, json{{"ok", true}, {"orders", arr}});
  });

  // Admin: mark order status
  svr.Post("/api/admin/status", [&](const httplib::Request &req, httplib::Response &res) {
    if (admin_token.empty())
      return send_json(res, 503, json{{"ok", false}, {"error", "ADMIN_TOKEN set nahi hai."}});
    if (!check_admin(req, admin_token))
      return send_json(res, 401, json{{"ok", false}, {"error", "Galat token."}});
    json body;
    try {
      body = json::parse(req.body);
    } catch (...) {
      return send_json(res, 400, json{{"ok", false}, {"error", "Bad JSON"}});
    }
    std::string id = body.value("id", "");
    std::string st = body.value("status", "");
    static const std::vector<std::string> allowed = {"new", "confirmed",
                                                     "shipped", "delivered",
                                                     "cancelled"};
    if (std::find(allowed.begin(), allowed.end(), st) == allowed.end())
      return send_json(res, 400, json{{"ok", false}, {"error", "Status galat hai."}});
    std::string err;
    if (!db_update_status(id, st, err))
      return send_json(res, 404, json{{"ok", false}, {"error", "Order nahi mila: " + err}});
    send_json(res, 200, json{{"ok", true}});
  });

  // Admin: download prescription
  svr.Get("/api/admin/prescription/([A-Za-z0-9_-]+)",
          [&](const httplib::Request &req, httplib::Response &res) {
            if (admin_token.empty())
              return send_json(res, 503, json{{"ok", false}, {"error", "ADMIN_TOKEN set nahi hai."}});
            if (!check_admin(req, admin_token))
              return send_json(res, 401, json{{"ok", false}, {"error", "Galat token."}});
            std::string id = req.matches[1];
            std::string err;
            PGconn *c = db_connect(err);
            if (!c)
              return send_json(res, 503, json{{"ok", false}, {"error", "Database connect nahi hua."}});
            const char *sql =
                "SELECT prescription_name, encode(prescription, 'base64') FROM orders WHERE id = $1 LIMIT 1";
            PGresult *r = db_exec(c, sql, {id}, err);
            if (!r) {
              PQfinish(c);
              return send_json(res, 500, json{{"ok", false}, {"error", "Query fail: " + err}});
            }
            if (PQntuples(r) == 0 || PQgetisnull(r, 0, 1)) {
              PQclear(r);
              PQfinish(c);
              return send_json(res, 404, json{{"ok", false}, {"error", "Prescription nahi mila."}});
            }
            std::string fname = pg_field(r, 0, 0);
            std::string bytes = base64_decode(pg_field(r, 0, 1));
            PQclear(r);
            PQfinish(c);
            std::string ext = lower(fs::path(fname).extension().string());
            std::string ctype = "application/octet-stream";
            if (ext == ".pdf") ctype = "application/pdf";
            else if (ext == ".jpg" || ext == ".jpeg") ctype = "image/jpeg";
            else if (ext == ".png") ctype = "image/png";
            else if (ext == ".webp") ctype = "image/webp";
            res.set_header("Content-Disposition",
                           "inline; filename=\"" + sanitize_filename(fname) + "\"");
            res.set_content(bytes, ctype);
          });

  // ----- static website -----
  if (!fs::exists(g_public_dir))
    std::cerr << "[WARN] public dir not found: " << g_public_dir << "\n";
  svr.set_mount_point("/", g_public_dir);

  svr.set_error_handler([](const httplib::Request &, httplib::Response &res) {
    if (res.status == 404 && res.body.empty())
      res.set_content("404 — page nahi mila.", "text/plain; charset=utf-8");
  });

  int port = std::atoi(port_s.c_str());
  std::cout << "Westaar Medicine Store v" << APP_VERSION << " listening on 0.0.0.0:"
            << port << " | data=" << g_data_dir << " | public=" << g_public_dir
            << " | admin=" << (admin_token.empty() ? "OFF" : "ON") << std::endl;
  svr.listen("0.0.0.0", port);
  return 0;
}

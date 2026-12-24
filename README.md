# Ayurvedic Medicine Store

Ek C++17 website jo Render par chalti hai: PostgreSQL me orders, Brevo/Resend se email, aur customer ke liye tracking page.

## Kya kya hai

- **Website** (`public/`) — Westaar Wellness ke 21 products (naam, size, category, DP price, MRP, discount, photo), search + category filter, cart, checkout form.
- **Product photos** — `public/images/<id>.svg` placeholder (naam + pack size). Asli photo daalne ke liye usi naam se `.jpg` file `public/images/` me rakho aur `data/products.json` me `"image"` ka path badal do.
- **Stock status** — `data/products.json` me har product par `"in_stock": true/false`. `false` hone par card par "Stock me nahi" dikhta hai aur server bhi order reject karta hai.
- **Shipping** — `data/products.json` me `"shipping": {"fee": 60, "free_above": 999}`. ₹999 se upar free. Server aur website dono wahi hisaab lagate hain.
- **Checkout** — naam, mobile, email (optional), address, city, state, pincode, notes, prescription upload (PDF/JPG/PNG, max 8 MB) aur Terms checkbox.
- **Orders → PostgreSQL** — table `orders`: customer (JSONB), items (JSONB), subtotal, shipping, total, notes, prescription file (BYTEA, DB me), status, email flags. Koi JSON file nahi.
- **Email** — order aate hi aapko mail (prescription attached) aur customer ko confirmation mail (agar email diya ho). Brevo ya Resend ke HTTPS API se.
- **Order tracking** — `/track.html`: customer order ID + mobile number daal kar status dekhta hai (new → confirmed → shipped → delivered).
- **Admin** — `/admin.html`: token daal kar saare orders, status badlo, prescription file dekho/download karo.
- **Legal pages** — `/terms.html`, `/privacy.html`, `/refund.html`.

## Settings: `.env` file

Saari settings ek hi file me hain — repo root ka **`.env`**. Server start hote hi use padhta hai, Render dashboard me env var daalne ki zaroorat nahi (dashboard ke env var ho to wo `.env` ko override karte hain).

`.env` me kya-kya hai:

| Key | Kya daalein |
|---|---|
| `DATABASE_URL` | Neon ka connection string (`?sslmode=require` ke saath) |
| `SITE_URL` | site ka URL (Render par `https://<service>.onrender.com`) |
| `ADMIN_TOKEN` | `/admin.html` ka password |
| `EMAIL_PROVIDER` | `brevo` ya `resend` |
| `EMAIL_API_KEY` | provider ki API key |
| `EMAIL_FROM` | verified sender email |
| `EMAIL_FROM_NAME` | `Westaar Medicine Store` |
| `ORDER_EMAIL_TO` | aapka email (comma se 2-3) |
| `AWS_ENDPOINT_URL_S3` | Neon Storage endpoint (`https://<branch>.storage.c-<N>.<region>.aws.neon.tech`) |
| `AWS_REGION` | `us-east-2` |
| `AWS_ACCESS_KEY_ID` | Neon credential ka `token_id` |
| `AWS_SECRET_ACCESS_KEY` | Neon credential ka `s3_secret_access_key` |
| `BUCKET` | `uploads` |
| `BUCKET_PUBLIC_URL` | optional (default `<endpoint>/<bucket>`) |

`.env` GitHub me commit hoti hai, isliye usme asli password/keys daalne ke baad repo private rakhna (ya testing ke baad rotate kar lena).

## Render par deploy

1. GitHub par repo banao, is folder ka content push karo.
2. Render → **New → Web Service** → repo choose karo (Dockerfile khud pehchaan lega). `render.yaml` bhi hai.
3. `.env` me `DATABASE_URL` aur baaki values bhar do (repo me edit karke push kar do, ya Render dashboard me env var daal do).
4. Deploy ke baad `https://<service>.onrender.com/api/health` kholo — `"db": true` aur `"bucket": "uploads"` aana chahiye.
5. Neon free plan me 0.5 GB storage milta hai; suspend hone par agla connection apne aap jagaa deta hai.

## Product images Neon Object Storage (bucket) me

Neon project ke andar hi S3-style bucket hota hai. Server startup par `public/images/` ki saari files bucket me `products/<file>` par upload kar deta hai (jo pehle se hai use chhod deta hai), aur `/api/products` me image ka URL bucket se aata hai.

Values `.env` me daalo (Neon Console → **Connect → Storage** tab → S3 client snippet se copy karo):

| Variable | Kya daalein |
|---|---|
| `AWS_ENDPOINT_URL_S3` | `https://<branch>.storage.c-<N>.<region>.aws.neon.tech` |
| `AWS_REGION` | `us-east-2` (aapka region) |
| `AWS_ACCESS_KEY_ID` | credential ka `token_id` (`nak_live_...`) |
| `AWS_SECRET_ACCESS_KEY` | credential ka `s3_secret_access_key` (`nsk_live_...`) |
| `BUCKET` | `uploads` |
| `BUCKET_PUBLIC_URL` | optional — default `<endpoint>/<bucket>` |

Zaroori: bucket ka access level **public_read** hona chahiye, tabhi `<endpoint>/uploads/products/<file>` bina login khulta hai. Agar bucket Private bana hai (access level baad me badal nahi sakta), to Console se naya bucket `public` visibility ke saath banao aur `BUCKET` me uska naam do. Bucket configure na ho to server local `public/images/` use karta hai — dono kaam karte hain.

## Email provider

**Brevo (free 300 mail/day):** brevo.com par account → **Senders** me apna email verify → **SMTP & API → API Keys** se key. Env: `EMAIL_PROVIDER=brevo`, `EMAIL_FROM=<verified email>`, `EMAIL_API_KEY=<key>`, `ORDER_EMAIL_TO=<aapka email>`.

**Resend:** resend.com → API key. Env: `EMAIL_PROVIDER=resend`, `EMAIL_FROM=onboarding@resend.dev`, `EMAIL_API_KEY=<key>`, `ORDER_EMAIL_TO=<account wala email>`.

Local testing ke liye `EMAIL_DRY_RUN=1` — mail nahi jaata, console par print hota hai.

## Local par chalana

```bash
make
./westaar-server          # .env se settings leta hai
```

## Files

```
server.cpp          C++17 server (httplib + nlohmann/json + libpq)
.env                saari settings (DB, email, bucket) — yahi edit karo
vendor/             httplib.h, json.hpp
public/             index.html, track.html, orders.html, admin.html, terms.html,
                    privacy.html, refund.html, style.css, app.js, images/
data/products.json  product catalog + shipping config
Dockerfile          Render build (g++ + libpq-dev → libpq5 + curl)
render.yaml         Render blueprint (web service; DATABASE_URL env se)
Makefile            local build
```

## Zaroori baatein

- Prices Westaar Wellness ki official site (westaarwellness.com/products.php) se 24 Dec 2026 ko liye gaye distributor (DP) prices hain. Official site par price badle to `data/products.json` update karo.
- Payment **Cash on Delivery**; shipping ₹60, ₹999 se upar free.
- Har order par prescription upload zaroori hai. Prescription file DB me save hoti hai aur admin page se dekhi ja sakti hai.
- Yeh Ayurvedic products hain; website par koi bimari ke ilaaj ka daawa nahi kiya gaya.

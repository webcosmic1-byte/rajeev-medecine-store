/* Westaar Medicine Store — frontend (vanilla JS) */
(function () {
  "use strict";

  var state = {
    products: [],
    cart: {},          // { id: qty }
    category: "All",
    query: "",
    shipping: { fee: 60, free_above: 999 }
  };

  var CART_KEY = "wst_cart_v1";
  var $ = function (id) { return document.getElementById(id); };
  var rupee = function (n) { return "₹" + Number(n).toLocaleString("en-IN"); };

  function esc(s) {
    return String(s == null ? "" : s)
      .replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;").replace(/'/g, "&#39;");
  }

  function loadCart() {
    try {
      var raw = localStorage.getItem(CART_KEY);
      var obj = raw ? JSON.parse(raw) : {};
      if (obj && typeof obj === "object") state.cart = obj;
    } catch (e) { state.cart = {}; }
  }
  function saveCart() {
    try { localStorage.setItem(CART_KEY, JSON.stringify(state.cart)); } catch (e) {}
  }

  function productById(id) {
    for (var i = 0; i < state.products.length; i++)
      if (state.products[i].id === id) return state.products[i];
    return null;
  }

  function cartLines() {
    var out = [];
    Object.keys(state.cart).forEach(function (id) {
      var p = productById(id);
      var qty = state.cart[id];
      if (p && qty > 0) out.push({ p: p, qty: qty, line: p.price * qty, mrpLine: p.mrp * qty });
    });
    return out;
  }

  function cartTotals() {
    var subtotal = 0, mrp = 0, count = 0;
    cartLines().forEach(function (l) { subtotal += l.line; mrp += l.mrpLine; count += l.qty; });
    var fee = Number(state.shipping.fee || 0);
    var freeAbove = Number(state.shipping.free_above || 0);
    var shipping = (count === 0) ? 0 : ((freeAbove > 0 && subtotal >= freeAbove) ? 0 : fee);
    return { subtotal: subtotal, shipping: shipping, total: subtotal + shipping,
             mrp: mrp, save: mrp - subtotal, count: count };
  }

  /* ---------- render ---------- */

  function renderChips() {
    var cats = ["All"];
    state.products.forEach(function (p) {
      if (cats.indexOf(p.category) === -1) cats.push(p.category);
    });
    $("chips").innerHTML = cats.map(function (c) {
      return '<button type="button" class="chip' + (c === state.category ? " active" : "") +
        '" data-cat="' + esc(c) + '">' + esc(c) + "</button>";
    }).join("");
  }

  function visibleProducts() {
    var q = state.query.trim().toLowerCase();
    return state.products.filter(function (p) {
      if (state.category !== "All" && p.category !== state.category) return false;
      if (!q) return true;
      return (p.name + " " + p.size + " " + p.category + " " + p.description).toLowerCase().indexOf(q) !== -1;
    });
  }

  function renderGrid() {
    var list = visibleProducts();
    $("productMeta").textContent = list.length + " products";
    if (!list.length) {
      $("grid").innerHTML = '<p class="empty">Koi product nahi mila. Doosra naam try karein.</p>';
      return;
    }
    $("grid").innerHTML = list.map(function (p) {
      var qty = state.cart[p.id] || 0;
      var off = p.mrp > p.price ? Math.round((1 - p.price / p.mrp) * 100) : 0;
      var outOfStock = p.in_stock === false;
      var action;
      if (outOfStock) {
        action = '<button class="btn btn-ghost btn-block" type="button" disabled>Stock me nahi</button>';
      } else if (qty > 0) {
        action = '<div class="qty-inline">' +
            '<button type="button" data-dec="' + esc(p.id) + '" aria-label="Kam karein">−</button>' +
            "<span>" + qty + "</span>" +
            '<button type="button" data-inc="' + esc(p.id) + '" aria-label="Zyada karein">+</button>' +
          "</div>";
      } else {
        action = '<button class="btn btn-primary btn-block" type="button" data-add="' + esc(p.id) + '">Cart me daalein</button>';
      }
      var media = p.image
        ? '<img class="card-media" src="' + esc(p.image) + '" alt="' + esc(p.name) + '" loading="lazy" onerror="this.onerror=null;this.style.display=\'none\'">'
        : '<div class="card-media">' + esc(p.name.slice(0, 2).toUpperCase()) + "</div>";
      return '<article class="card' + (outOfStock ? ' out' : '') + '">' +
        media +
        '<div class="card-body">' +
          '<span class="tag">' + esc(p.category) + "</span>" +
          "<h3>" + esc(p.name) + "</h3>" +
          '<p class="size">' + esc(p.size) + "</p>" +
          '<p class="desc">' + esc(p.description) + "</p>" +
          '<div class="price-row"><span class="price">' + rupee(p.price) + "</span>" +
            (off > 0 ? '<span class="mrp">' + rupee(p.mrp) + '</span><span class="off">' + off + "% off</span>" : "") +
          "</div>" + action +
        "</div></article>";
    }).join("");
  }

  function renderCart() {
    var lines = cartLines();
    var t = cartTotals();
    $("cartCount").textContent = t.count;
    $("cartMrp").textContent = rupee(t.mrp);
    $("cartSave").textContent = rupee(t.save);
    $("cartShipping").textContent = t.shipping === 0 ? "Free" : rupee(t.shipping);
    $("cartTotal").textContent = rupee(t.total);
    $("checkoutBtn").disabled = lines.length === 0;

    if (!lines.length) {
      $("cartItems").innerHTML = '<p class="empty">Cart khali hai. Products me se kuch add karein.</p>';
    } else {
      $("cartItems").innerHTML = lines.map(function (l) {
        return '<div class="ci">' +
          '<div class="ci-media">' + esc(l.p.name.slice(0, 2).toUpperCase()) + "</div>" +
          '<div class="ci-info">' +
            "<h4>" + esc(l.p.name) + "</h4>" +
            "<p>" + esc(l.p.size) + " · " + rupee(l.p.price) + " × " + l.qty + " = <b>" + rupee(l.line) + "</b></p>" +
            '<div class="ci-row">' +
              '<div class="qty-inline">' +
                '<button type="button" data-dec="' + esc(l.p.id) + '" aria-label="Kam karein">−</button>' +
                "<span>" + l.qty + "</span>" +
                '<button type="button" data-inc="' + esc(l.p.id) + '" aria-label="Zyada karein">+</button>' +
              "</div>" +
              '<button type="button" class="ci-remove" data-remove="' + esc(l.p.id) + '">Hataayein</button>' +
            "</div>" +
          "</div></div>";
      }).join("");
    }
    renderSummary();
  }

  function renderSummary() {
    var lines = cartLines();
    var t = cartTotals();
    var html = lines.map(function (l) {
      return '<div class="row"><span>' + esc(l.p.name) + " × " + l.qty + "</span><span>" + rupee(l.line) + "</span></div>";
    }).join("");
    html += '<div class="row"><span>Shipping</span><span>' + (t.shipping === 0 ? "Free" : rupee(t.shipping)) + "</span></div>";
    html += '<div class="row total"><span>Total (Cash on Delivery)</span><span>' + rupee(t.total) + "</span></div>";
    $("orderSummary").innerHTML = html;
  }

  /* ---------- cart actions ---------- */

  function setQty(id, qty) {
    if (qty <= 0) delete state.cart[id];
    else state.cart[id] = Math.min(qty, 50);
    saveCart();
    renderGrid();
    renderCart();
  }

  function addToCart(id) { setQty(id, (state.cart[id] || 0) + 1); }

  function openCart() {
    $("cartDrawer").classList.add("open");
    $("cartDrawer").setAttribute("aria-hidden", "false");
    $("overlay").hidden = false;
    document.body.style.overflow = "hidden";
  }
  function closeCart() {
    $("cartDrawer").classList.remove("open");
    $("cartDrawer").setAttribute("aria-hidden", "true");
    $("overlay").hidden = true;
    document.body.style.overflow = "";
  }

  function openCheckout() {
    if (cartLines().length === 0) return;
    closeCart();
    $("checkoutModal").hidden = false;
    $("successBox").hidden = true;
    $("orderForm").hidden = false;
    $("formError").hidden = true;
    document.body.style.overflow = "hidden";
    renderSummary();
  }
  function closeCheckout() {
    $("checkoutModal").hidden = true;
    document.body.style.overflow = "";
  }

  /* ---------- order submit ---------- */

  function showError(msg) {
    var el = $("formError");
    el.textContent = msg;
    el.hidden = false;
  }

  function validateForm() {
    var name = $("fName").value.trim();
    var phone = $("fPhone").value.replace(/\D/g, "");
    var email = $("fEmail").value.trim();
    var address = $("fAddress").value.trim();
    var city = $("fCity").value.trim();
    var stateName = $("fState").value.trim();
    var pincode = $("fPincode").value.trim();
    var file = $("fPrescription").files[0];

    if (name.length < 2) return "Apna naam likhein.";
    if (phone.length === 12 && phone.indexOf("91") === 0) phone = phone.slice(2);
    if (phone.length === 11 && phone[0] === "0") phone = phone.slice(1);
    if (!/^[6-9]\d{9}$/.test(phone)) return "Sahi 10-digit mobile number daalein.";
    if (email && !/^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(email)) return "Email sahi nahi lag raha.";
    if (address.length < 10) return "Poora delivery address daalein.";
    if (!city) return "City likhein.";
    if (!stateName) return "State likhein.";
    if (!/^\d{6}$/.test(pincode)) return "6-digit pincode daalein.";
    if (!file) return "Doctor ka prescription upload karna zaroori hai.";
    if (file.size > 8 * 1024 * 1024) return "Prescription file 8 MB se chhoti honi chahiye.";
    if (!$("fTerms").checked) return "Terms & Conditions accept karna zaroori hai.";
    return null;
  }

  function submitOrder(ev) {
    ev.preventDefault();
    $("formError").hidden = true;
    var problem = validateForm();
    if (problem) return showError(problem);

    var items = cartLines().map(function (l) { return { id: l.p.id, qty: l.qty }; });
    var fd = new FormData();
    fd.append("name", $("fName").value.trim());
    fd.append("phone", $("fPhone").value.trim());
    fd.append("email", $("fEmail").value.trim());
    fd.append("address", $("fAddress").value.trim());
    fd.append("city", $("fCity").value.trim());
    fd.append("state", $("fState").value.trim());
    fd.append("pincode", $("fPincode").value.trim());
    fd.append("notes", $("fNotes").value.trim());
    fd.append("items", JSON.stringify(items));
    fd.append("prescription", $("fPrescription").files[0]);
    fd.append("terms", $("fTerms").checked ? "1" : "0");

    var btn = $("submitOrder");
    btn.disabled = true;
    btn.textContent = "Bhej rahe hain…";

    fetch("/api/orders", { method: "POST", body: fd })
      .then(function (r) { return r.json().then(function (j) { return { ok: r.ok, body: j }; }); })
      .then(function (res) {
        if (!res.ok || !res.body.ok) throw new Error((res.body && res.body.error) || "Order nahi gaya.");
        saveMyOrder(res.body, {
          name: $("fName").value.trim(),
          phone: $("fPhone").value.trim(),
          email: $("fEmail").value.trim(),
          address: $("fAddress").value.trim(),
          city: $("fCity").value.trim(),
          state: $("fState").value.trim(),
          pincode: $("fPincode").value.trim(),
          notes: $("fNotes").value.trim()
        });
        $("successId").textContent = res.body.order_id;
        $("orderForm").hidden = true;
        $("successBox").hidden = false;
        state.cart = {};
        saveCart();
        renderGrid();
        renderCart();
        $("orderForm").reset();
      })
      .catch(function (err) {
        showError(err.message || "Kuch galat ho gaya. Internet check karke dobara try karein.");
      })
      .then(function () {
        btn.disabled = false;
        btn.textContent = "Order bhejein";
      });
  }

  /* ---------- my orders (browser localStorage) ---------- */

  var MY_ORDERS_KEY = "wst_my_orders_v1";

  function saveMyOrder(resp, customer) {
    try {
      var list = [];
      var raw = localStorage.getItem(MY_ORDERS_KEY);
      if (raw) list = JSON.parse(raw) || [];
      if (!Array.isArray(list)) list = [];
      list.unshift({
        id: resp.order_id,
        created_at: resp.created_at,
        total: resp.total,
        items: resp.items || [],
        customer: customer,
        status: "Order bheja gaya"
      });
      if (list.length > 20) list = list.slice(0, 20);
      localStorage.setItem(MY_ORDERS_KEY, JSON.stringify(list));
    } catch (e) { /* storage full ya band ho to bhi order ja chuka hai */ }
  }

  /* ---------- events ---------- */

  document.addEventListener("click", function (e) {
    var el = e.target.closest("[data-add],[data-inc],[data-dec],[data-remove],[data-cat]");
    if (!el) return;
    if (el.dataset.add) addToCart(el.dataset.add);
    if (el.dataset.inc) setQty(el.dataset.inc, (state.cart[el.dataset.inc] || 0) + 1);
    if (el.dataset.dec) setQty(el.dataset.dec, (state.cart[el.dataset.dec] || 0) - 1);
    if (el.dataset.remove) setQty(el.dataset.remove, 0);
    if (el.dataset.cat) {
      state.category = el.dataset.cat;
      renderChips();
      renderGrid();
    }
  });

  $("cartBtn").addEventListener("click", openCart);
  $("closeCart").addEventListener("click", closeCart);
  $("overlay").addEventListener("click", closeCart);
  $("checkoutBtn").addEventListener("click", openCheckout);
  $("closeCheckout").addEventListener("click", closeCheckout);
  $("cancelCheckout").addEventListener("click", closeCheckout);
  $("successClose").addEventListener("click", closeCheckout);
  $("orderForm").addEventListener("submit", submitOrder);
  $("search").addEventListener("input", function (e) {
    state.query = e.target.value;
    renderGrid();
  });
  document.addEventListener("keydown", function (e) {
    if (e.key === "Escape") { closeCart(); closeCheckout(); }
  });

  /* ---------- boot ---------- */

  $("year").textContent = new Date().getFullYear();
  loadCart();
  fetch("/api/products")
    .then(function (r) { return r.json(); })
    .then(function (doc) {
      state.products = (doc.products || []).filter(function (p) { return p && p.id; });
      if (doc.shipping && typeof doc.shipping === "object") {
        state.shipping = { fee: Number(doc.shipping.fee || 0), free_above: Number(doc.shipping.free_above || 0) };
      }
      renderChips();
      renderGrid();
      renderCart();
    })
    .catch(function () {
      $("productMeta").textContent = "Products load nahi ho paye — page refresh karein.";
    });
})();

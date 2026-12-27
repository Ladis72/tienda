#include "gestoretiquetascatalogo.h"

#include <QRegularExpression>
#include <QSet>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>
#include <cmath>

QStringList GestorEtiquetasCatalogo::gruposPorDefecto() {
  return {QStringLiteral("General"),
          QStringLiteral("Dieta y alérgenos"),
          QStringLiteral("Objetivo / Salud"),
          QStringLiteral("Tipo de producto"),
          QStringLiteral("Temporada / Campaña"),
          QStringLiteral("Promoción"),
          QStringLiteral("Interna (solo tienda)")};
}

QString GestorEtiquetasCatalogo::quitarDiacriticos(const QString &texto) {
  QString decomposed = texto.normalized(QString::NormalizationForm_D);
  QString out;
  out.reserve(decomposed.size());
  for (const QChar &ch : decomposed) {
    if (ch.category() != QChar::Mark_NonSpacing &&
        ch.category() != QChar::Mark_SpacingCombining) {
      out.append(ch);
    }
  }
  return out;
}

QString GestorEtiquetasCatalogo::singularizarTokenEs(const QString &token) {
  // Evitar tocar códigos cortos o tokens muy breves
  if (token.size() <= 3)
    return token;

  // Palabras invariables habituales terminadas en 's'
  static const QSet<QString> invariables = {
      QStringLiteral("gratis"), QStringLiteral("virus"),
      QStringLiteral("stress"), QStringLiteral("estres"),
      QStringLiteral("detox"),  QStringLiteral("plus"),
      QStringLiteral("dos"),    QStringLiteral("tres"),
      QStringLiteral("seis"),   QStringLiteral("piel"),
      QStringLiteral("gris")};
  if (invariables.contains(token))
    return token;

  // Plurales en -ces (ej. "rapices" -> "rapiz", "eficaces" -> "eficaz")
  if (token.endsWith(QLatin1String("ces")) && token.size() > 4)
    return token.left(token.size() - 3) + QLatin1Char('z');

  // Plurales en -es tras consonante habitual (ej. "naturales" -> "natural", "azucares" -> "azucar")
  if (token.endsWith(QLatin1String("es")) && token.size() > 4) {
    const QChar prev = token.at(token.size() - 3);
    if (prev == QLatin1Char('r') || prev == QLatin1Char('l') ||
        prev == QLatin1Char('n') || prev == QLatin1Char('d') ||
        prev == QLatin1Char('j')) {
      return token.left(token.size() - 2);
    }
  }

  // Plurales en -s tras vocal (ej. "veganos" -> "vegano", "glutenes" ya tratado arriba)
  if (token.endsWith(QLatin1Char('s'))) {
    const QChar prev = token.at(token.size() - 2);
    if (prev == QLatin1Char('a') || prev == QLatin1Char('e') ||
        prev == QLatin1Char('i') || prev == QLatin1Char('o') ||
        prev == QLatin1Char('u')) {
      return token.left(token.size() - 1);
    }
  }

  return token;
}

QString GestorEtiquetasCatalogo::normalizarClaveCanonica(const QString &texto) {
  QString s = quitarDiacriticos(texto.trimmed().toLower());

  // Reemplazar cualquier separador o puntuación por un espacio
  static const QRegularExpression reNoAlnum(QStringLiteral("[^a-z0-9]+"));
  s.replace(reNoAlnum, QStringLiteral(" "));
  s = s.trimmed();
  if (s.isEmpty())
    return QString();

  // Singularización ligera token a token para reducir duplicados singular/plural
  const QStringList tokens = s.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  QStringList normalizados;
  normalizados.reserve(tokens.size());
  for (const QString &tok : tokens) {
    normalizados.append(singularizarTokenEs(tok));
  }
  return normalizados.join(QLatin1Char(' '));
}

QString GestorEtiquetasCatalogo::generarSlug(const QString &texto) {
  QString s = quitarDiacriticos(texto.trimmed().toLower());
  static const QRegularExpression reNoAlnum(QStringLiteral("[^a-z0-9]+"));
  s.replace(reNoAlnum, QStringLiteral("-"));
  static const QRegularExpression reBordes(QStringLiteral("^-+|-+$"));
  s.remove(reBordes);
  return s;
}

int GestorEtiquetasCatalogo::distanciaLevenshtein(const QString &a,
                                                  const QString &b) {
  const int n = a.size();
  const int m = b.size();
  if (n == 0)
    return m;
  if (m == 0)
    return n;

  QVector<int> prev(m + 1), curr(m + 1);
  for (int j = 0; j <= m; ++j)
    prev[j] = j;

  for (int i = 1; i <= n; ++i) {
    curr[0] = i;
    const QChar ca = a.at(i - 1);
    for (int j = 1; j <= m; ++j) {
      const int coste = (ca == b.at(j - 1)) ? 0 : 1;
      curr[j] = std::min({prev[j] + 1, curr[j - 1] + 1, prev[j - 1] + coste});
    }
    prev.swap(curr);
  }
  return prev[m];
}

double GestorEtiquetasCatalogo::similitudLexica(const QString &a,
                                                const QString &b) {
  const QString ca = normalizarClaveCanonica(a);
  const QString cb = normalizarClaveCanonica(b);
  if (ca.isEmpty() || cb.isEmpty())
    return 0.0;
  if (ca == cb)
    return 1.0;

  // Similitud de edición sobre la cadena canónica completa
  const int maxLen = std::max(ca.size(), cb.size());
  const double simLev =
      1.0 - (static_cast<double>(distanciaLevenshtein(ca, cb)) / maxLen);

  // Similitud de conjuntos de tokens (Jaccard) para detectar orden invertido
  const QStringList la = ca.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  const QStringList lb = cb.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  const QSet<QString> sa(la.begin(), la.end());
  const QSet<QString> sb(lb.begin(), lb.end());
  const int inter = (sa & sb).size();
  const int uni = (sa | sb).size();
  const double simJac = (uni > 0) ? (static_cast<double>(inter) / uni) : 0.0;

  // Tomar la métrica más alta para no perder ni erratas ni palabras invertidas
  return std::max(simLev, simJac);
}

CoincidenciaEtiqueta GestorEtiquetasCatalogo::buscarCoincidencia(
    QSqlDatabase db, const QString &texto, const QString &uuidExcluir,
    double umbralLexico) {
  CoincidenciaEtiqueta res;
  if (!db.isValid() || !db.isOpen())
    return res;

  const QString clave = normalizarClaveCanonica(texto);
  if (clave.isEmpty())
    return res;

  // 1. Comprobación exacta por clave_canonica en etiquetas_catalogo activas
  {
    QSqlQuery q(db);
    q.prepare(
        "SELECT uuid, nombre, slug, clave_canonica, grupo, color_hex, "
        "       visible_web, COALESCE(wc_tag_id, 0), activo "
        "FROM etiquetas_catalogo "
        "WHERE clave_canonica = ? AND activo = 1 AND uuid <> ? "
        "LIMIT 1");
    q.addBindValue(clave);
    q.addBindValue(uuidExcluir);
    if (q.exec() && q.next()) {
      res.tipo = TipoCoincidenciaEtiqueta::Exacta;
      res.similitud = 1.0;
      res.etiqueta.uuid = q.value(0).toString();
      res.etiqueta.nombre = q.value(1).toString();
      res.etiqueta.slug = q.value(2).toString();
      res.etiqueta.claveCanonica = q.value(3).toString();
      res.etiqueta.grupo = q.value(4).toString();
      res.etiqueta.colorHex = q.value(5).toString();
      res.etiqueta.visibleWeb = (q.value(6).toInt() != 0);
      res.etiqueta.wcTagId = q.value(7).toInt();
      res.etiqueta.activo = (q.value(8).toInt() != 0);
      return res;
    }
  }

  // 2. Comprobación exacta por alias registrado en etiqueta_alias
  {
    QSqlQuery q(db);
    q.prepare(
        "SELECT e.uuid, e.nombre, e.slug, e.clave_canonica, e.grupo, "
        "       e.color_hex, e.visible_web, COALESCE(e.wc_tag_id, 0), "
        "       e.activo, a.alias "
        "FROM etiqueta_alias a "
        "INNER JOIN etiquetas_catalogo e ON e.uuid = a.etiqueta_uuid "
        "WHERE a.alias_canonico = ? AND a.activo = 1 AND e.activo = 1 "
        "  AND e.uuid <> ? "
        "LIMIT 1");
    q.addBindValue(clave);
    q.addBindValue(uuidExcluir);
    if (q.exec() && q.next()) {
      res.tipo = TipoCoincidenciaEtiqueta::Alias;
      res.similitud = 1.0;
      res.etiqueta.uuid = q.value(0).toString();
      res.etiqueta.nombre = q.value(1).toString();
      res.etiqueta.slug = q.value(2).toString();
      res.etiqueta.claveCanonica = q.value(3).toString();
      res.etiqueta.grupo = q.value(4).toString();
      res.etiqueta.colorHex = q.value(5).toString();
      res.etiqueta.visibleWeb = (q.value(6).toInt() != 0);
      res.etiqueta.wcTagId = q.value(7).toInt();
      res.etiqueta.activo = (q.value(8).toInt() != 0);
      res.aliasCoincidente = q.value(9).toString();
      return res;
    }
  }

  // 3. Similitud léxica contra etiquetas activas y sus alias activos
  const QList<EtiquetaCatalogo> todas = listarEtiquetas(db);
  double mejorSim = 0.0;
  EtiquetaCatalogo mejorEt;
  QString mejorAlias;

  for (const EtiquetaCatalogo &et : todas) {
    if (et.uuid == uuidExcluir)
      continue;
    const double sNombre = similitudLexica(clave, et.claveCanonica);
    if (sNombre > mejorSim) {
      mejorSim = sNombre;
      mejorEt = et;
      mejorAlias.clear();
    }
  }

  // Revisar también alias existentes para capturar erratas sobre sinónimos
  {
    QSqlQuery qAlias(db);
    qAlias.prepare(
        "SELECT a.alias, a.alias_canonico, e.uuid, e.nombre, e.slug, "
        "       e.clave_canonica, e.grupo, e.color_hex, e.visible_web, "
        "       COALESCE(e.wc_tag_id, 0), e.activo "
        "FROM etiqueta_alias a "
        "INNER JOIN etiquetas_catalogo e ON e.uuid = a.etiqueta_uuid "
        "WHERE a.activo = 1 AND e.activo = 1 AND e.uuid <> ?");
    qAlias.addBindValue(uuidExcluir);
    if (qAlias.exec()) {
      while (qAlias.next()) {
        const double sAlias =
            similitudLexica(clave, qAlias.value(1).toString());
        if (sAlias > mejorSim) {
          mejorSim = sAlias;
          mejorAlias = qAlias.value(0).toString();
          mejorEt.uuid = qAlias.value(2).toString();
          mejorEt.nombre = qAlias.value(3).toString();
          mejorEt.slug = qAlias.value(4).toString();
          mejorEt.claveCanonica = qAlias.value(5).toString();
          mejorEt.grupo = qAlias.value(6).toString();
          mejorEt.colorHex = qAlias.value(7).toString();
          mejorEt.visibleWeb = (qAlias.value(8).toInt() != 0);
          mejorEt.wcTagId = qAlias.value(9).toInt();
          mejorEt.activo = (qAlias.value(10).toInt() != 0);
        }
      }
    }
  }

  if (mejorSim >= umbralLexico) {
    res.tipo = TipoCoincidenciaEtiqueta::SimilarLexica;
    res.etiqueta = mejorEt;
    res.aliasCoincidente = mejorAlias;
    res.similitud = mejorSim;
  }
  return res;
}

QList<EtiquetaCatalogo> GestorEtiquetasCatalogo::listarEtiquetas(
    QSqlDatabase db, const QString &filtroTexto, const QString &grupo,
    int filtroWeb, bool incluirInactivas) {
  QList<EtiquetaCatalogo> lista;
  if (!db.isValid() || !db.isOpen())
    return lista;

  QString sql = QStringLiteral(
      "SELECT e.uuid, e.nombre, e.slug, e.clave_canonica, e.grupo, "
      "       e.color_hex, e.visible_web, COALESCE(e.wc_tag_id, 0), e.activo, "
      "       (SELECT COUNT(*) FROM articulo_etiquetas ae "
      "        WHERE ae.etiqueta_uuid = e.uuid AND ae.activo = 1) AS num_art, "
      "       (SELECT COUNT(*) FROM etiqueta_alias al "
      "        WHERE al.etiqueta_uuid = e.uuid AND al.activo = 1) AS num_alias "
      "FROM etiquetas_catalogo e WHERE 1=1 ");

  QVariantList binds;
  if (!incluirInactivas) {
    sql += QStringLiteral(" AND e.activo = 1 ");
  }
  if (!grupo.trimmed().isEmpty()) {
    sql += QStringLiteral(" AND e.grupo = ? ");
    binds.append(grupo.trimmed());
  }
  if (filtroWeb == 0 || filtroWeb == 1) {
    sql += QStringLiteral(" AND e.visible_web = ? ");
    binds.append(filtroWeb);
  }
  const QString txt = filtroTexto.trimmed();
  if (!txt.isEmpty()) {
    const QString like = QStringLiteral("%") + txt + QStringLiteral("%");
    sql += QStringLiteral(
        " AND (e.nombre LIKE ? OR e.slug LIKE ? OR e.grupo LIKE ? "
        "      OR EXISTS (SELECT 1 FROM etiqueta_alias al2 "
        "                 WHERE al2.etiqueta_uuid = e.uuid AND al2.activo = 1 "
        "                 AND al2.alias LIKE ?)) ");
    binds.append(like);
    binds.append(like);
    binds.append(like);
    binds.append(like);
  }
  sql += QStringLiteral(" ORDER BY e.grupo ASC, e.nombre ASC");

  QSqlQuery q(db);
  q.prepare(sql);
  for (const QVariant &v : binds)
    q.addBindValue(v);

  if (q.exec()) {
    while (q.next()) {
      EtiquetaCatalogo et;
      et.uuid = q.value(0).toString();
      et.nombre = q.value(1).toString();
      et.slug = q.value(2).toString();
      et.claveCanonica = q.value(3).toString();
      et.grupo = q.value(4).toString();
      et.colorHex = q.value(5).toString();
      et.visibleWeb = (q.value(6).toInt() != 0);
      et.wcTagId = q.value(7).toInt();
      et.activo = (q.value(8).toInt() != 0);
      et.numArticulos = q.value(9).toInt();
      et.numAlias = q.value(10).toInt();
      lista.append(et);
    }
  }
  return lista;
}

EtiquetaCatalogo GestorEtiquetasCatalogo::obtenerEtiquetaPorUuid(
    QSqlDatabase db, const QString &uuid) {
  EtiquetaCatalogo et;
  if (!db.isValid() || !db.isOpen() || uuid.trimmed().isEmpty())
    return et;

  QSqlQuery q(db);
  q.prepare(
      "SELECT uuid, nombre, slug, clave_canonica, grupo, color_hex, "
      "       visible_web, COALESCE(wc_tag_id, 0), activo "
      "FROM etiquetas_catalogo WHERE uuid = ? LIMIT 1");
  q.addBindValue(uuid.trimmed());
  if (q.exec() && q.next()) {
    et.uuid = q.value(0).toString();
    et.nombre = q.value(1).toString();
    et.slug = q.value(2).toString();
    et.claveCanonica = q.value(3).toString();
    et.grupo = q.value(4).toString();
    et.colorHex = q.value(5).toString();
    et.visibleWeb = (q.value(6).toInt() != 0);
    et.wcTagId = q.value(7).toInt();
    et.activo = (q.value(8).toInt() != 0);
  }
  return et;
}

QStringList GestorEtiquetasCatalogo::listarGrupos(QSqlDatabase db) {
  QStringList grupos = gruposPorDefecto();
  QSet<QString> vistos(grupos.begin(), grupos.end());

  if (db.isValid() && db.isOpen()) {
    QSqlQuery q(db);
    if (q.exec("SELECT DISTINCT grupo FROM etiquetas_catalogo "
               "WHERE activo = 1 AND grupo IS NOT NULL AND grupo <> '' "
               "ORDER BY grupo ASC")) {
      while (q.next()) {
        const QString g = q.value(0).toString().trimmed();
        if (!g.isEmpty() && !vistos.contains(g)) {
          grupos.append(g);
          vistos.insert(g);
        }
      }
    }
  }
  return grupos;
}

bool GestorEtiquetasCatalogo::crearEtiqueta(QSqlDatabase db,
                                            const QString &nombre,
                                            const QString &grupo,
                                            const QString &colorHex,
                                            bool visibleWeb, int idTiendaOrigen,
                                            QString *uuidOut,
                                            QString *errorOut) {
  if (!db.isValid() || !db.isOpen()) {
    if (errorOut)
      *errorOut = QStringLiteral("Base de datos no disponible.");
    return false;
  }

  const QString nomLimpio = nombre.trimmed();
  const QString clave = normalizarClaveCanonica(nomLimpio);
  const QString slugBase = generarSlug(nomLimpio);
  if (nomLimpio.isEmpty() || clave.isEmpty() || slugBase.isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("El nombre de la etiqueta no es válido.");
    return false;
  }

  const QString grpLimpio =
      grupo.trimmed().isEmpty() ? QStringLiteral("General") : grupo.trimmed();
  const QString colorLimpio =
      colorHex.trimmed().isEmpty() ? QStringLiteral("#1976d2") : colorHex.trimmed();

  // Si ya existía una etiqueta desactivada con la misma clave_canonica, reactivarla
  QSqlQuery qCheck(db);
  qCheck.prepare(
      "SELECT uuid, activo FROM etiquetas_catalogo WHERE clave_canonica = ? LIMIT 1");
  qCheck.addBindValue(clave);
  if (qCheck.exec() && qCheck.next()) {
    const QString uuidEx = qCheck.value(0).toString();
    const bool estabaActiva = (qCheck.value(1).toInt() != 0);
    if (estabaActiva) {
      if (errorOut)
        *errorOut = QStringLiteral(
            "Ya existe una etiqueta activa equivalente (%1).").arg(clave);
      return false;
    }

    QSqlQuery qReact(db);
    qReact.prepare(
        "UPDATE etiquetas_catalogo "
        "SET nombre = ?, grupo = ?, color_hex = ?, visible_web = ?, "
        "    activo = 1, id_tienda_origen = ? "
        "WHERE uuid = ?");
    qReact.addBindValue(nomLimpio);
    qReact.addBindValue(grpLimpio);
    qReact.addBindValue(colorLimpio);
    qReact.addBindValue(visibleWeb ? 1 : 0);
    qReact.addBindValue(idTiendaOrigen);
    qReact.addBindValue(uuidEx);
    if (!qReact.exec()) {
      if (errorOut)
        *errorOut = qReact.lastError().text();
      return false;
    }
    if (uuidOut)
      *uuidOut = uuidEx;
    return true;
  }

  // Asegurar unicidad de slug por si hubiera colisión con otro registro
  QString slugFinal = slugBase;
  int sufijo = 2;
  while (true) {
    QSqlQuery qSlug(db);
    qSlug.prepare("SELECT COUNT(*) FROM etiquetas_catalogo WHERE slug = ?");
    qSlug.addBindValue(slugFinal);
    if (!qSlug.exec() || !qSlug.next() || qSlug.value(0).toInt() == 0)
      break;
    slugFinal = QStringLiteral("%1-%2").arg(slugBase).arg(sufijo++);
  }

  const QString nuevoUuid =
      QUuid::createUuid().toString(QUuid::WithoutBraces);
  QSqlQuery qIns(db);
  qIns.prepare(
      "INSERT INTO etiquetas_catalogo "
      "(uuid, nombre, slug, clave_canonica, grupo, color_hex, visible_web, "
      " activo, id_tienda_origen) "
      "VALUES (?, ?, ?, ?, ?, ?, ?, 1, ?)");
  qIns.addBindValue(nuevoUuid);
  qIns.addBindValue(nomLimpio);
  qIns.addBindValue(slugFinal);
  qIns.addBindValue(clave);
  qIns.addBindValue(grpLimpio);
  qIns.addBindValue(colorLimpio);
  qIns.addBindValue(visibleWeb ? 1 : 0);
  qIns.addBindValue(idTiendaOrigen);
  if (!qIns.exec()) {
    if (errorOut)
      *errorOut = qIns.lastError().text();
    return false;
  }
  if (uuidOut)
    *uuidOut = nuevoUuid;
  return true;
}

bool GestorEtiquetasCatalogo::actualizarEtiqueta(QSqlDatabase db,
                                                 const QString &uuid,
                                                 const QString &nombre,
                                                 const QString &grupo,
                                                 const QString &colorHex,
                                                 bool visibleWeb,
                                                 QString *errorOut) {
  if (!db.isValid() || !db.isOpen()) {
    if (errorOut)
      *errorOut = QStringLiteral("Base de datos no disponible.");
    return false;
  }

  const QString nomLimpio = nombre.trimmed();
  const QString clave = normalizarClaveCanonica(nomLimpio);
  const QString slugBase = generarSlug(nomLimpio);
  if (nomLimpio.isEmpty() || clave.isEmpty() || slugBase.isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("El nombre de la etiqueta no es válido.");
    return false;
  }

  // Verificar que la nueva clave_canonica no choque con otra etiqueta
  QSqlQuery qCheck(db);
  qCheck.prepare(
      "SELECT COUNT(*) FROM etiquetas_catalogo "
      "WHERE clave_canonica = ? AND uuid <> ?");
  qCheck.addBindValue(clave);
  qCheck.addBindValue(uuid);
  if (qCheck.exec() && qCheck.next() && qCheck.value(0).toInt() > 0) {
    if (errorOut)
      *errorOut = QStringLiteral(
          "Ya existe otra etiqueta con el mismo significado canónico.");
    return false;
  }

  // Mantener slug único
  QString slugFinal = slugBase;
  int sufijo = 2;
  while (true) {
    QSqlQuery qSlug(db);
    qSlug.prepare(
        "SELECT COUNT(*) FROM etiquetas_catalogo WHERE slug = ? AND uuid <> ?");
    qSlug.addBindValue(slugFinal);
    qSlug.addBindValue(uuid);
    if (!qSlug.exec() || !qSlug.next() || qSlug.value(0).toInt() == 0)
      break;
    slugFinal = QStringLiteral("%1-%2").arg(slugBase).arg(sufijo++);
  }

  QSqlQuery qUpd(db);
  qUpd.prepare(
      "UPDATE etiquetas_catalogo "
      "SET nombre = ?, slug = ?, clave_canonica = ?, grupo = ?, "
      "    color_hex = ?, visible_web = ? "
      "WHERE uuid = ?");
  qUpd.addBindValue(nomLimpio);
  qUpd.addBindValue(slugFinal);
  qUpd.addBindValue(clave);
  qUpd.addBindValue(grupo.trimmed().isEmpty() ? QStringLiteral("General")
                                              : grupo.trimmed());
  qUpd.addBindValue(colorHex.trimmed().isEmpty() ? QStringLiteral("#1976d2")
                                                 : colorHex.trimmed());
  qUpd.addBindValue(visibleWeb ? 1 : 0);
  qUpd.addBindValue(uuid);
  if (!qUpd.exec()) {
    if (errorOut)
      *errorOut = qUpd.lastError().text();
    return false;
  }
  return true;
}

bool GestorEtiquetasCatalogo::desactivarEtiqueta(QSqlDatabase db,
                                                 const QString &uuid,
                                                 QString *errorOut) {
  if (!db.isValid() || !db.isOpen() || uuid.trimmed().isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("Etiqueta no válida.");
    return false;
  }

  if (!db.transaction()) {
    if (errorOut)
      *errorOut = QStringLiteral("No se pudo iniciar la transacción.");
    return false;
  }

  QSqlQuery q(db);
  q.prepare("UPDATE etiquetas_catalogo SET activo = 0 WHERE uuid = ?");
  q.addBindValue(uuid);
  if (!q.exec()) {
    if (errorOut)
      *errorOut = q.lastError().text();
    db.rollback();
    return false;
  }

  QSqlQuery qAlias(db);
  qAlias.prepare("UPDATE etiqueta_alias SET activo = 0 WHERE etiqueta_uuid = ?");
  qAlias.addBindValue(uuid);
  if (!qAlias.exec()) {
    if (errorOut)
      *errorOut = qAlias.lastError().text();
    db.rollback();
    return false;
  }

  QSqlQuery qArt(db);
  qArt.prepare("UPDATE articulo_etiquetas SET activo = 0 WHERE etiqueta_uuid = ?");
  qArt.addBindValue(uuid);
  if (!qArt.exec()) {
    if (errorOut)
      *errorOut = qArt.lastError().text();
    db.rollback();
    return false;
  }

  if (!db.commit()) {
    if (errorOut)
      *errorOut = db.lastError().text();
    db.rollback();
    return false;
  }
  return true;
}

QList<AliasEtiqueta> GestorEtiquetasCatalogo::listarAlias(
    QSqlDatabase db, const QString &etiquetaUuid) {
  QList<AliasEtiqueta> lista;
  if (!db.isValid() || !db.isOpen() || etiquetaUuid.trimmed().isEmpty())
    return lista;

  QSqlQuery q(db);
  q.prepare(
      "SELECT uuid, etiqueta_uuid, alias, alias_canonico, activo "
      "FROM etiqueta_alias "
      "WHERE etiqueta_uuid = ? AND activo = 1 "
      "ORDER BY alias ASC");
  q.addBindValue(etiquetaUuid.trimmed());
  if (q.exec()) {
    while (q.next()) {
      AliasEtiqueta a;
      a.uuid = q.value(0).toString();
      a.etiquetaUuid = q.value(1).toString();
      a.alias = q.value(2).toString();
      a.aliasCanonico = q.value(3).toString();
      a.activo = (q.value(4).toInt() != 0);
      lista.append(a);
    }
  }
  return lista;
}

bool GestorEtiquetasCatalogo::agregarAlias(QSqlDatabase db,
                                           const QString &etiquetaUuid,
                                           const QString &alias,
                                           int idTiendaOrigen,
                                           QString *errorOut) {
  if (!db.isValid() || !db.isOpen()) {
    if (errorOut)
      *errorOut = QStringLiteral("Base de datos no disponible.");
    return false;
  }

  const QString aliasLimpio = alias.trimmed();
  const QString canonico = normalizarClaveCanonica(aliasLimpio);
  if (etiquetaUuid.trimmed().isEmpty() || aliasLimpio.isEmpty() ||
      canonico.isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("El alias no puede estar vacío.");
    return false;
  }

  // No permitir crear un alias igual a la clave canónica de una etiqueta activa
  {
    QSqlQuery qEt(db);
    qEt.prepare(
        "SELECT nombre FROM etiquetas_catalogo "
        "WHERE clave_canonica = ? AND activo = 1 LIMIT 1");
    qEt.addBindValue(canonico);
    if (qEt.exec() && qEt.next()) {
      if (errorOut)
        *errorOut = QStringLiteral(
            "Ya existe una etiqueta principal equivalente: '%1'.")
                        .arg(qEt.value(0).toString());
      return false;
    }
  }

  // Si ya existe en etiqueta_alias, reactivar o avisar si pertenece a otra activa
  {
    QSqlQuery qCheck(db);
    qCheck.prepare(
        "SELECT a.uuid, a.etiqueta_uuid, a.activo, e.nombre "
        "FROM etiqueta_alias a "
        "LEFT JOIN etiquetas_catalogo e ON e.uuid = a.etiqueta_uuid "
        "WHERE a.alias_canonico = ? LIMIT 1");
    qCheck.addBindValue(canonico);
    if (qCheck.exec() && qCheck.next()) {
      const QString aliasUuid = qCheck.value(0).toString();
      const QString etActual = qCheck.value(1).toString();
      const bool activa = (qCheck.value(2).toInt() != 0);
      const QString nomActual = qCheck.value(3).toString();

      if (activa && etActual != etiquetaUuid) {
        if (errorOut)
          *errorOut = QStringLiteral(
              "Ese sinónimo ya está asignado a la etiqueta '%1'.")
                          .arg(nomActual);
        return false;
      }

      QSqlQuery qUpd(db);
      qUpd.prepare(
          "UPDATE etiqueta_alias "
          "SET etiqueta_uuid = ?, alias = ?, activo = 1, id_tienda_origen = ? "
          "WHERE uuid = ?");
      qUpd.addBindValue(etiquetaUuid);
      qUpd.addBindValue(aliasLimpio);
      qUpd.addBindValue(idTiendaOrigen);
      qUpd.addBindValue(aliasUuid);
      if (!qUpd.exec()) {
        if (errorOut)
          *errorOut = qUpd.lastError().text();
        return false;
      }
      return true;
    }
  }

  QSqlQuery qIns(db);
  qIns.prepare(
      "INSERT INTO etiqueta_alias "
      "(uuid, etiqueta_uuid, alias, alias_canonico, activo, id_tienda_origen) "
      "VALUES (?, ?, ?, ?, 1, ?)");
  qIns.addBindValue(QUuid::createUuid().toString(QUuid::WithoutBraces));
  qIns.addBindValue(etiquetaUuid);
  qIns.addBindValue(aliasLimpio);
  qIns.addBindValue(canonico);
  qIns.addBindValue(idTiendaOrigen);
  if (!qIns.exec()) {
    if (errorOut)
      *errorOut = qIns.lastError().text();
    return false;
  }
  return true;
}

bool GestorEtiquetasCatalogo::eliminarAlias(QSqlDatabase db,
                                            const QString &aliasUuid,
                                            QString *errorOut) {
  if (!db.isValid() || !db.isOpen() || aliasUuid.trimmed().isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("Alias no válido.");
    return false;
  }

  QSqlQuery q(db);
  q.prepare("UPDATE etiqueta_alias SET activo = 0 WHERE uuid = ?");
  q.addBindValue(aliasUuid.trimmed());
  if (!q.exec()) {
    if (errorOut)
      *errorOut = q.lastError().text();
    return false;
  }
  return true;
}

QList<ParDuplicadoEtiqueta> GestorEtiquetasCatalogo::detectarPosiblesDuplicados(
    QSqlDatabase db, double umbralLexico) {
  QList<ParDuplicadoEtiqueta> pares;
  const QList<EtiquetaCatalogo> todas = listarEtiquetas(db);
  const int n = todas.size();

  for (int i = 0; i < n; ++i) {
    for (int j = i + 1; j < n; ++j) {
      const EtiquetaCatalogo &a = todas.at(i);
      const EtiquetaCatalogo &b = todas.at(j);
      const double sim = similitudLexica(a.claveCanonica, b.claveCanonica);
      if (sim >= umbralLexico) {
        ParDuplicadoEtiqueta par;
        // Proponer como destino la etiqueta con más artículos (o la que ya tiene wc_tag_id)
        const bool preferirB =
            (b.numArticulos > a.numArticulos) ||
            (b.numArticulos == a.numArticulos && b.wcTagId > 0 && a.wcTagId <= 0);
        if (preferirB) {
          par.origen = a;
          par.destino = b;
        } else {
          par.origen = b;
          par.destino = a;
        }
        par.similitud = sim;
        par.motivo = (sim >= 0.999)
                         ? QStringLiteral("Clave canónica equivalente")
                         : QStringLiteral("Similitud léxica (%1%)")
                               .arg(qRound(sim * 100.0));
        pares.append(par);
      }
    }
  }

  std::sort(pares.begin(), pares.end(),
            [](const ParDuplicadoEtiqueta &p1, const ParDuplicadoEtiqueta &p2) {
              return p1.similitud > p2.similitud;
            });
  return pares;
}

bool GestorEtiquetasCatalogo::fusionarEtiquetas(QSqlDatabase db,
                                                const QString &uuidOrigen,
                                                const QString &uuidDestino,
                                                int idTiendaOrigen,
                                                QString *errorOut) {
  if (!db.isValid() || !db.isOpen() || uuidOrigen.trimmed().isEmpty() ||
      uuidDestino.trimmed().isEmpty() || uuidOrigen == uuidDestino) {
    if (errorOut)
      *errorOut = QStringLiteral("Selecciona dos etiquetas distintas para fusionar.");
    return false;
  }

  const EtiquetaCatalogo origen = obtenerEtiquetaPorUuid(db, uuidOrigen);
  const EtiquetaCatalogo destino = obtenerEtiquetaPorUuid(db, uuidDestino);
  if (origen.uuid.isEmpty() || destino.uuid.isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("Alguna de las etiquetas no existe.");
    return false;
  }

  if (!db.transaction()) {
    if (errorOut)
      *errorOut = QStringLiteral("No se pudo iniciar la transacción de fusión.");
    return false;
  }

  // 1. Obtener los artículos vinculados a la etiqueta origen y reasignarlos a destino
  QStringList codsOrigen;
  {
    QSqlQuery qArts(db);
    qArts.prepare(
        "SELECT cod FROM articulo_etiquetas WHERE etiqueta_uuid = ? AND activo = 1");
    qArts.addBindValue(uuidOrigen);
    if (!qArts.exec()) {
      if (errorOut)
        *errorOut = qArts.lastError().text();
      db.rollback();
      return false;
    }
    while (qArts.next())
      codsOrigen.append(qArts.value(0).toString());
  }

  for (const QString &cod : codsOrigen) {
    QSqlQuery qExists(db);
    qExists.prepare(
        "SELECT uuid FROM articulo_etiquetas "
        "WHERE cod = ? AND etiqueta_uuid = ? LIMIT 1");
    qExists.addBindValue(cod);
    qExists.addBindValue(uuidDestino);
    if (qExists.exec() && qExists.next()) {
      // Ya existía relación (activa o inactiva) con destino: reactivarla
      QSqlQuery qAct(db);
      qAct.prepare(
          "UPDATE articulo_etiquetas SET activo = 1, id_tienda_origen = ? "
          "WHERE uuid = ?");
      qAct.addBindValue(idTiendaOrigen);
      qAct.addBindValue(qExists.value(0).toString());
      if (!qAct.exec()) {
        if (errorOut)
          *errorOut = qAct.lastError().text();
        db.rollback();
        return false;
      }
    } else {
      QSqlQuery qIns(db);
      qIns.prepare(
          "INSERT INTO articulo_etiquetas "
          "(uuid, cod, etiqueta_uuid, activo, id_tienda_origen) "
          "VALUES (?, ?, ?, 1, ?)");
      qIns.addBindValue(QUuid::createUuid().toString(QUuid::WithoutBraces));
      qIns.addBindValue(cod);
      qIns.addBindValue(uuidDestino);
      qIns.addBindValue(idTiendaOrigen);
      if (!qIns.exec()) {
        if (errorOut)
          *errorOut = qIns.lastError().text();
        db.rollback();
        return false;
      }
    }
  }

  // Dar de baja lógica las relaciones antiguas con origen
  {
    QSqlQuery qOffArt(db);
    qOffArt.prepare(
        "UPDATE articulo_etiquetas SET activo = 0 WHERE etiqueta_uuid = ?");
    qOffArt.addBindValue(uuidOrigen);
    if (!qOffArt.exec()) {
      if (errorOut)
        *errorOut = qOffArt.lastError().text();
      db.rollback();
      return false;
    }
  }

  // 2. Reasignar los alias existentes de origen hacia destino
  {
    QSqlQuery qMoveAlias(db);
    qMoveAlias.prepare(
        "UPDATE etiqueta_alias SET etiqueta_uuid = ?, id_tienda_origen = ? "
        "WHERE etiqueta_uuid = ? AND activo = 1");
    qMoveAlias.addBindValue(uuidDestino);
    qMoveAlias.addBindValue(idTiendaOrigen);
    qMoveAlias.addBindValue(uuidOrigen);
    if (!qMoveAlias.exec()) {
      if (errorOut)
        *errorOut = qMoveAlias.lastError().text();
      db.rollback();
      return false;
    }
  }

  // 3. Desactivar primero la etiqueta origen para evitar colisión si su nombre pasa a alias
  {
    QSqlQuery qOffEt(db);
    qOffEt.prepare(
        "UPDATE etiquetas_catalogo SET activo = 0, id_tienda_origen = ? "
        "WHERE uuid = ?");
    qOffEt.addBindValue(idTiendaOrigen);
    qOffEt.addBindValue(uuidOrigen);
    if (!qOffEt.exec()) {
      if (errorOut)
        *errorOut = qOffEt.lastError().text();
      db.rollback();
      return false;
    }
  }

  // 4. Registrar el nombre de la etiqueta origen como alias de destino (anti-recreación)
  const QString canonOrigen = normalizarClaveCanonica(origen.nombre);
  if (!canonOrigen.isEmpty() && canonOrigen != destino.claveCanonica) {
    QSqlQuery qCheckAlias(db);
    qCheckAlias.prepare(
        "SELECT uuid FROM etiqueta_alias WHERE alias_canonico = ? LIMIT 1");
    qCheckAlias.addBindValue(canonOrigen);
    if (qCheckAlias.exec() && qCheckAlias.next()) {
      QSqlQuery qUpdAlias(db);
      qUpdAlias.prepare(
          "UPDATE etiqueta_alias "
          "SET etiqueta_uuid = ?, alias = ?, activo = 1, id_tienda_origen = ? "
          "WHERE uuid = ?");
      qUpdAlias.addBindValue(uuidDestino);
      qUpdAlias.addBindValue(origen.nombre);
      qUpdAlias.addBindValue(idTiendaOrigen);
      qUpdAlias.addBindValue(qCheckAlias.value(0).toString());
      if (!qUpdAlias.exec()) {
        if (errorOut)
          *errorOut = qUpdAlias.lastError().text();
        db.rollback();
        return false;
      }
    } else {
      QSqlQuery qInsAlias(db);
      qInsAlias.prepare(
          "INSERT INTO etiqueta_alias "
          "(uuid, etiqueta_uuid, alias, alias_canonico, activo, id_tienda_origen) "
          "VALUES (?, ?, ?, ?, 1, ?)");
      qInsAlias.addBindValue(QUuid::createUuid().toString(QUuid::WithoutBraces));
      qInsAlias.addBindValue(uuidDestino);
      qInsAlias.addBindValue(origen.nombre);
      qInsAlias.addBindValue(canonOrigen);
      qInsAlias.addBindValue(idTiendaOrigen);
      if (!qInsAlias.exec()) {
        if (errorOut)
          *errorOut = qInsAlias.lastError().text();
        db.rollback();
        return false;
      }
    }
  }

  if (!db.commit()) {
    if (errorOut)
      *errorOut = db.lastError().text();
    db.rollback();
    return false;
  }
  return true;
}

QList<int> GestorEtiquetasCatalogo::obtenerWcTagIdsArticulo(
    QSqlDatabase db, const QString &cod) {
  QList<int> ids;
  if (!db.isValid() || !db.isOpen() || cod.trimmed().isEmpty())
    return ids;

  QSqlQuery q(db);
  q.prepare(
      "SELECT DISTINCT e.wc_tag_id "
      "FROM articulo_etiquetas ae "
      "INNER JOIN etiquetas_catalogo e ON e.uuid = ae.etiqueta_uuid "
      "WHERE ae.cod = ? AND ae.activo = 1 AND e.activo = 1 "
      "  AND e.visible_web = 1 AND e.wc_tag_id IS NOT NULL AND e.wc_tag_id > 0 "
      "ORDER BY e.wc_tag_id ASC");
  q.addBindValue(cod.trimmed());
  if (q.exec()) {
    while (q.next()) {
      const int id = q.value(0).toInt();
      if (id > 0)
        ids.append(id);
    }
  }
  return ids;
}

QList<EtiquetaCatalogo> GestorEtiquetasCatalogo::listarEtiquetasArticulo(
    QSqlDatabase db, const QString &cod) {
  QList<EtiquetaCatalogo> lista;
  if (!db.isValid() || !db.isOpen() || cod.trimmed().isEmpty())
    return lista;

  QSqlQuery q(db);
  q.prepare(
      "SELECT e.uuid, e.nombre, e.slug, e.clave_canonica, e.grupo, "
      "       e.color_hex, e.visible_web, COALESCE(e.wc_tag_id, 0), e.activo "
      "FROM articulo_etiquetas ae "
      "INNER JOIN etiquetas_catalogo e ON e.uuid = ae.etiqueta_uuid "
      "WHERE ae.cod = ? AND ae.activo = 1 AND e.activo = 1 "
      "ORDER BY e.grupo ASC, e.nombre ASC");
  q.addBindValue(cod.trimmed());
  if (q.exec()) {
    while (q.next()) {
      EtiquetaCatalogo et;
      et.uuid = q.value(0).toString();
      et.nombre = q.value(1).toString();
      et.slug = q.value(2).toString();
      et.claveCanonica = q.value(3).toString();
      et.grupo = q.value(4).toString();
      et.colorHex = q.value(5).toString();
      et.visibleWeb = (q.value(6).toInt() != 0);
      et.wcTagId = q.value(7).toInt();
      et.activo = (q.value(8).toInt() != 0);
      lista.append(et);
    }
  }
  return lista;
}

bool GestorEtiquetasCatalogo::asignarEtiquetaArticulo(
    QSqlDatabase db, const QString &cod, const QString &etiquetaUuid,
    int idTiendaOrigen, QString *errorOut) {
  const QString codLimpio = cod.trimmed();
  const QString uuidLimpio = etiquetaUuid.trimmed();
  if (!db.isValid() || !db.isOpen() || codLimpio.isEmpty() ||
      uuidLimpio.isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("Artículo o etiqueta no válidos.");
    return false;
  }

  // Si ya existía relación (activa o desactivada), reactivarla
  QSqlQuery qEx(db);
  qEx.prepare(
      "SELECT uuid FROM articulo_etiquetas "
      "WHERE cod = ? AND etiqueta_uuid = ? LIMIT 1");
  qEx.addBindValue(codLimpio);
  qEx.addBindValue(uuidLimpio);
  if (qEx.exec() && qEx.next()) {
    QSqlQuery qUpd(db);
    qUpd.prepare(
        "UPDATE articulo_etiquetas SET activo = 1, id_tienda_origen = ? "
        "WHERE uuid = ?");
    qUpd.addBindValue(idTiendaOrigen);
    qUpd.addBindValue(qEx.value(0).toString());
    if (!qUpd.exec()) {
      if (errorOut)
        *errorOut = qUpd.lastError().text();
      return false;
    }
    return true;
  }

  QSqlQuery qIns(db);
  qIns.prepare(
      "INSERT INTO articulo_etiquetas "
      "(uuid, cod, etiqueta_uuid, activo, id_tienda_origen) "
      "VALUES (?, ?, ?, 1, ?)");
  qIns.addBindValue(QUuid::createUuid().toString(QUuid::WithoutBraces));
  qIns.addBindValue(codLimpio);
  qIns.addBindValue(uuidLimpio);
  qIns.addBindValue(idTiendaOrigen);
  if (!qIns.exec()) {
    if (errorOut)
      *errorOut = qIns.lastError().text();
    return false;
  }
  return true;
}

bool GestorEtiquetasCatalogo::quitarEtiquetaArticulo(
    QSqlDatabase db, const QString &cod, const QString &etiquetaUuid,
    int idTiendaOrigen, QString *errorOut) {
  const QString codLimpio = cod.trimmed();
  const QString uuidLimpio = etiquetaUuid.trimmed();
  if (!db.isValid() || !db.isOpen() || codLimpio.isEmpty() ||
      uuidLimpio.isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("Artículo o etiqueta no válidos.");
    return false;
  }

  QSqlQuery q(db);
  q.prepare(
      "UPDATE articulo_etiquetas SET activo = 0, id_tienda_origen = ? "
      "WHERE cod = ? AND etiqueta_uuid = ?");
  q.addBindValue(idTiendaOrigen);
  q.addBindValue(codLimpio);
  q.addBindValue(uuidLimpio);
  if (!q.exec()) {
    if (errorOut)
      *errorOut = q.lastError().text();
    return false;
  }
  return true;
}

QSet<QString> GestorEtiquetasCatalogo::listarCodigosConEtiqueta(
    QSqlDatabase db, const QString &etiquetaUuid) {
  QSet<QString> cods;
  const QString uuidLimpio = etiquetaUuid.trimmed();
  if (!db.isValid() || !db.isOpen() || uuidLimpio.isEmpty())
    return cods;

  QSqlQuery q(db);
  q.prepare(
      "SELECT cod FROM articulo_etiquetas "
      "WHERE etiqueta_uuid = ? AND activo = 1");
  q.addBindValue(uuidLimpio);
  if (q.exec()) {
    while (q.next()) {
      cods.insert(q.value(0).toString().trimmed());
    }
  }
  return cods;
}

bool GestorEtiquetasCatalogo::actualizarWcTagId(QSqlDatabase db,
                                                const QString &uuid,
                                                int wcTagId,
                                                QString *errorOut) {
  if (!db.isValid() || !db.isOpen() || uuid.trimmed().isEmpty()) {
    if (errorOut)
      *errorOut = QStringLiteral("Base de datos o UUID no válidos.");
    return false;
  }

  QSqlQuery q(db);
  q.prepare(
      "UPDATE etiquetas_catalogo SET wc_tag_id = ? WHERE uuid = ?");
  if (wcTagId > 0)
    q.addBindValue(wcTagId);
  else
    q.addBindValue(QVariant());
  q.addBindValue(uuid.trimmed());
  if (!q.exec()) {
    if (errorOut)
      *errorOut = q.lastError().text();
    return false;
  }
  return true;
}

bool GestorEtiquetasCatalogo::sincronizarTagRemoto(
    QSqlDatabase db, int wcTagId, const QString &nombre, const QString &slug,
    int idTiendaOrigen, QString *accionOut, QString *errorOut) {
  if (!db.isValid() || !db.isOpen() || wcTagId <= 0 ||
      nombre.trimmed().isEmpty()) {
    if (accionOut)
      *accionOut = QStringLiteral("omitida");
    return false;
  }

  // 1. Si ya existe una etiqueta local con ese wc_tag_id, damos por enlazada
  {
    QSqlQuery q(db);
    q.prepare(
        "SELECT uuid FROM etiquetas_catalogo "
        "WHERE wc_tag_id = ? AND activo = 1 LIMIT 1");
    q.addBindValue(wcTagId);
    if (q.exec() && q.next()) {
      if (accionOut)
        *accionOut = QStringLiteral("enlazada");
      return true;
    }
  }

  // 2. Comprobar por clave_canonica y por alias (evita duplicados semánticos)
  const QString nomLimpio = nombre.trimmed();
  const CoincidenciaEtiqueta coinc =
      buscarCoincidencia(db, nomLimpio, QString(), 1.0);
  if (coinc.tipo == TipoCoincidenciaEtiqueta::Exacta) {
    if (coinc.etiqueta.wcTagId <= 0) {
      if (!actualizarWcTagId(db, coinc.etiqueta.uuid, wcTagId, errorOut))
        return false;
    }
    if (accionOut)
      *accionOut = QStringLiteral("enlazada");
    return true;
  }
  if (coinc.tipo == TipoCoincidenciaEtiqueta::Alias) {
    if (coinc.etiqueta.wcTagId <= 0) {
      if (!actualizarWcTagId(db, coinc.etiqueta.uuid, wcTagId, errorOut))
        return false;
    }
    if (accionOut)
      *accionOut = QStringLiteral("alias");
    return true;
  }

  // También comprobar coincidencia por slug remoto si difiere del nombre
  if (!slug.trimmed().isEmpty()) {
    const CoincidenciaEtiqueta coincSlug =
        buscarCoincidencia(db, slug.trimmed(), QString(), 1.0);
    if (coincSlug.tipo == TipoCoincidenciaEtiqueta::Exacta ||
        coincSlug.tipo == TipoCoincidenciaEtiqueta::Alias) {
      if (coincSlug.etiqueta.wcTagId <= 0) {
        if (!actualizarWcTagId(db, coincSlug.etiqueta.uuid, wcTagId, errorOut))
          return false;
      }
      if (accionOut)
        *accionOut = (coincSlug.tipo == TipoCoincidenciaEtiqueta::Alias)
                         ? QStringLiteral("alias")
                         : QStringLiteral("enlazada");
      return true;
    }
  }

  // 3. No existe equivalente local: importar como nueva etiqueta visible en web
  QString nuevoUuid;
  if (!crearEtiqueta(db, nomLimpio, QStringLiteral("General"),
                     QStringLiteral("#1976d2"), true, idTiendaOrigen,
                     &nuevoUuid, errorOut)) {
    return false;
  }
  if (!actualizarWcTagId(db, nuevoUuid, wcTagId, errorOut)) {
    return false;
  }
  if (accionOut)
    *accionOut = QStringLiteral("creada");
  return true;
}


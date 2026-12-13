#include "dialogconocimientoia.h"
#include "ui_dialogconocimientoia.h"
#include "dialogreglasalud.h"
#include "indexadorembeddings.h"
#include "configuracion.h"
#include "base_datos.h"
#include "syncmanager.h"
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QTextEdit>

extern Configuracion *conf;

// Lista de áreas y productos de salud por defecto
struct ReglaDefault {
    const char *categoria;
    const char *detonantes;
    const char *terminos_clave;
};

static const ReglaDefault REGLAS_POR_DEFECTO[] = {
    {
        "Articulaciones / Huesos / Dolor / Cartílagos",
        "articul, hueso, dolor, rodilla, espalda, lumbar, artrosis, artritis, cartilag, reuma, tendon, bursitis, tendinitis, fascitis, ciatica, esguince, osteoporosis, menisco, contractura, inflamacion",
        "colamag, curcurina, artripol, cannalges, colagen, curcuma, harpagofit, harpagofito, glucosamin, msm, condroitina, membrana, silici, magnesi, arnica, boswellia, acido hialuronico, vitamina d3, k2, calcio"
    },
    {
        "Colesterol / Salud Cardiovascular / Tensión",
        "colesterol, triglicerid, lipido, cardio, corazon, arterial, tension, hipertension, presion alta",
        "colestia, lecidol, ometrix, nivelcol, cardiepa, monacolina, levadura, arroz rojo, bergamota, omega, fitosterol, ajo negro, berberina, olivo, espino blanco, coenzima q10, policosanol, hibisco"
    },
    {
        "Digestión / Gases / Hígado / Tránsito / Detox",
        "digest, pesadez, gas, vientre, hinchazon, higado, hepatic, vesicula, reflujo, ardor, acidez, estomago, transito, estrenimient, diarrea, gastritis, colon irritable, helicobacter, intolerancia, gluten, lactosa",
        "carbomag, despatic, drenadiet, alivia tus gases, como un reloj, vientre plano, alcachofa, cardo mariano, desmodium, boldo, hinojo, probiotico, carbon vegetal, plantago, psyllium, sen, roha max, laxlino, cascara sagrada, enzimas digestivas, jengibre, rabano negro, bilixir, aloe vera, melena de leon, glutamina"
    },
    {
        "Sistema Inmune / Defensas / Garganta / Tos / Resfriados",
        "resfriad, gripe, tos, garganta, mucus, mucosidad, congestion, defensa, inmune, inmunidad, catarro, afon, bronquitis, anginas, faringitis, fiebre, constipado",
        "propol, echinacea, equinacea, tomillo, drosera, malvavisco, eucalipt, llanten, vitamina c, reishi, inmuno, bronpul, shiitake, maitake, cordyceps, uña de gato, astragalo, sauco, zinc, vitamina d, aprolis, lactoferrina, calostro"
    },
    {
        "Sueño / Insomnio / Nervios / Ansiedad / Estrés / Ánimo",
        "dormir, insomni, sueno, nervio, ansiedad, estres, relaj, depres, animo, despertar nocturno, bruxismo, tristeza, apatia, agobio",
        "sedaner, nervaplant, melatonina, valeriana, pasiflora, amapola, ashwagandha, triptofano, gaba, melisa, hiperico, rhodiola, azafran, l-teanina, magnesio, bisglicinato, lavanda, grifonia, 5-htp, flores de bach, tranquilin"
    },
    {
        "Circulación / Piernas cansadas / Varices / Retención",
        "circulac, piernas cansadas, pesadez piernas, varices, hemorroid, retencion, celulit, hinchazon piernas, hormigueo",
        "circular, flebodiet, ginkgo, castaño de indias, vid roja, rusco, hamamelis, centella, cola caballo, drenadiet, venox, diosmina, hesperidina, mirtilo, meliloto"
    },
    {
        "Vías Urinarias / Cistitis / Próstata / Riñón",
        "cistitis, orina, urinari, prostata, infeccion orina, arandano, rinon, piedra, calculo renal, arenilla, colico nefritico",
        "arandano rojo, cranberry, d-manosa, gayuba, sabal, epilobio, calabaza, resolutivo regium, herbensurina, rompepiedras, chancapiedra, ortosifon, cola de caballo, vara de oro"
    },
    {
        "Control de Peso / Saciedad / Quemagrasas",
        "adelgazar, peso, grasa, quemagrasa, sacian, dieta, retencion liquidos",
        "drenadiet, controla tu peso, carnitina, glucomanano, garcinia, te verde, fucus, chitosan"
    },
    {
        "Memoria / Rendimiento / Cansancio / Vitalidad",
        "memoria, estudio, concentrac, cansanci, fatiga, agotamient, energia, vitalidad",
        "aktiner, jalea, ginseng, eleuterococo, bacopa, fosfatidilserina, coenzima q10, guarana, maca"
    },
    {
        "Menopausia / Salud Femenina / Sofocos",
        "menopaus, sofocos, regla, menstrua, ciclo, hormon, perimenopausia, sequedad vaginal, sindrome premenstrual, dolor menstrual, libido",
        "isoflavonas, cimicifuga, onagra, salvia, sauzgatillo, probidiet intimo, trebol rojo, dong quai, maca, vitawoman, ciclopausa, lupulo, borraja"
    },
    {
        "Piel / Dermatitis / Acné / Protección Solar",
        "piel, dermatitis, atopica, eczema, psoriasis, acne, grano, mancha, cicatriz, quemadura, picor, rojez, sequedad, solar, fotoprotector, arruga",
        "aloe vera, calendula, rosa mosqueta, arbol de te, onagra, borraja, colageno, acido hialuronico, bardana, centella, spf, fotoprotector, zinc"
    },
    {
        "Cabello / Caída / Uñas / Caspa",
        "cabello, pelo, caida, alopecia, caspa, unas, fragil, quebradiz, champu, tinte",
        "biotina, levadura de cerveza, queratina, silicio, cola de caballo, cistina, mijo, sabal, zinc, champu anticaida, capilare, rhatma, corpore sano"
    },
    {
        "Glucosa / Diabetes / Control de Azúcar",
        "glucosa, azucar, diabetes, diabetico, glucemia, insulina, sin azucar, edulcorante, dulce",
        "berberina, cromo, picolinato, canela, gymnema, acido alfa lipoico, inulina, stevia, eritritol, xilitol, fenogreco, morera"
    },
    {
        "Alergias / Rinitis / Histamina / Polen",
        "alergia, alergico, polen, rinitis, estornudo, picor ojos, histamina, primavera, sinusitis, asma, acaros",
        "perilla, quercetina, sol de oro, helicriso, grosellero negro, reishi, bromelina, eufrasia, talergol, siniral, vitamina c"
    },
    {
        "Deporte / Musculatura / Recuperación",
        "deporte, gimnasio, entrenar, musculo, masa muscular, recuperacion, calambre, agujetas, resistencia, proteina",
        "proteina, creatina, bcaa, glutamina, arginina, carnitina, magnesio, potasio, electrolito, isotonico, barrita, aminoacido, cañamo"
    },
    {
        "Anemia / Hierro / Vitamina B12",
        "anemia, hierro bajo, ferritina, palidez, debilidad, falta hierro, vegano, vegetariano, b12, acido folico, embarazo",
        "hierro, ferro, floradix, floravital, espirulina, vitamina b12, metilcobalamina, acido folico, folato, polen"
    },
    {
        "Salud Ocular / Vista / Ojos Cansados",
        "vista, ojos, ocular, vision, pantalla, vista cansada, sequedad ocular, macula, conjuntivitis",
        "luteina, zeaxantina, arandano, mirtilo, astaxantina, eufrasia, omega 3, dha, betacaroteno, colirio"
    },
    {
        "Infantil / Niños / Crecimiento / Apetito",
        "nino, nina, infantil, bebe, colegio, crecimiento, apetito, no come, piojos, defensas ninos",
        "pediakid, junior, kids, infantil, jalea real infantil, vitamina d, omega 3 infantil, arbol de te, propolis infantil"
    },
    {
        "Parásitos / Candidiasis / Hongos / Flora Íntima",
        "parasito, lombriz, oxiuros, candida, candidiasis, hongo, micosis, infeccion vaginal, flujo, picor intimo",
        "oregano, semilla de pomelo, acido caprilico, lapacho, nogal, ajenjo, ajo, arbol de te, probidiet intimo, ergyphilus intima, lactibiane"
    },
    {
        "Cuidado Bucal / Encías / Aftas",
        "boca, encias, sangrado encias, afta, llaga, mal aliento, halitosis, caries, sensibilidad dental, dientes",
        "dentifrico, pasta dental, colutorio, xilitol, aloe vera, propolis, arbol de te, mirra, carbon activo, cepillo"
    }
};

/**
 * @brief Constructor del diálogo DialogConocimientoIA.
 */
DialogConocimientoIA::DialogConocimientoIA(QWidget *parent)
    : QDialog(parent),
      ui(new Ui::DialogConocimientoIA)
{
    ui->setupUi(this);
    asegurarTablaBaseDatos();
    configurarTabla();
    cargarDatos();

    IndexadorEmbeddings *idx = IndexadorEmbeddings::instancia();
    connect(idx, &IndexadorEmbeddings::progreso, this, &DialogConocimientoIA::onProgresoIndice);
    connect(idx, &IndexadorEmbeddings::indexacionFinalizada, this, &DialogConocimientoIA::onIndexacionFinalizada);
    connect(idx, &IndexadorEmbeddings::cacheActualizada, this, &DialogConocimientoIA::actualizarEstadoIndiceUI);

    // Cargar la caché en memoria desde disco o BD si todavía no ha sido inicializada
    if (idx->totalEnCache() == 0) {
        idx->cargarCache();
    }

    actualizarEstadoIndiceUI();
}

/**
 * @brief Destructor del diálogo.
 */
DialogConocimientoIA::~DialogConocimientoIA()
{
    delete ui;
}

/**
 * @brief Obtiene la conexión activa disponible.
 */
static QSqlDatabase obtenerBdConocimiento()
{
    QString connLocal = conf ? conf->getConexionLocal() : "DB";
    if (connLocal.isEmpty()) connLocal = "DB";
    if (QSqlDatabase::contains(connLocal)) {
        return QSqlDatabase::database(connLocal);
    }
    return QSqlDatabase::database();
}

/**
 * @brief Asegura la existencia de la tabla ia_conocimiento y siembra los valores predeterminados.
 */
void DialogConocimientoIA::asegurarTablaBaseDatos()
{
    QSqlDatabase db = obtenerBdConocimiento();
    if (!db.isOpen()) return;

    baseDatos::crearTablasIA(db);

    QSqlQuery q(db);
    // Comprobar si tiene registros
    q.exec("SELECT COUNT(*) FROM ia_conocimiento");
    if (q.next() && q.value(0).toInt() == 0) {
        // Sembrar valores por defecto
        for (const ReglaDefault &regla : REGLAS_POR_DEFECTO) {
            QSqlQuery ins(db);
            ins.prepare("INSERT INTO ia_conocimiento (categoria, detonantes, terminos_clave, activo) "
                        "VALUES (:cat, :det, :term, 1)");
            ins.bindValue(":cat", QString::fromUtf8(regla.categoria));
            ins.bindValue(":det", QString::fromUtf8(regla.detonantes));
            ins.bindValue(":term", QString::fromUtf8(regla.terminos_clave));
            ins.exec();
        }
    }
}

/**
 * @brief Configura las columnas y aspecto de la tabla de reglas.
 */
void DialogConocimientoIA::configurarTabla()
{
    ui->tableWidgetReglas->setColumnCount(5);
    QStringList headers = {"ID", "Categoría / Dolencia", "Palabras Detonantes", "Principios Activos / Marcas", "Activo"};
    ui->tableWidgetReglas->setHorizontalHeaderLabels(headers);

    ui->tableWidgetReglas->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    ui->tableWidgetReglas->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    ui->tableWidgetReglas->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    ui->tableWidgetReglas->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    ui->tableWidgetReglas->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);

    ui->tableWidgetReglas->setColumnHidden(0, true); // Ocultar ID interno
}

/**
 * @brief Carga las reglas desde la base de datos a la tabla visual.
 */
void DialogConocimientoIA::cargarDatos()
{
    QSqlDatabase db = obtenerBdConocimiento();
    if (!db.isOpen()) return;

    ui->tableWidgetReglas->setRowCount(0);

    QSqlQuery q(db);
    q.exec("SELECT id, categoria, detonantes, terminos_clave, activo FROM ia_conocimiento ORDER BY id ASC");

    int row = 0;
    while (q.next()) {
        ui->tableWidgetReglas->insertRow(row);

        // ID
        QTableWidgetItem *itemId = new QTableWidgetItem(q.value("id").toString());
        itemId->setFlags(itemId->flags() & ~Qt::ItemIsEditable);
        ui->tableWidgetReglas->setItem(row, 0, itemId);

        // Categoría
        QTableWidgetItem *itemCat = new QTableWidgetItem(q.value("categoria").toString());
        ui->tableWidgetReglas->setItem(row, 1, itemCat);

        // Detonantes
        QTableWidgetItem *itemDet = new QTableWidgetItem(q.value("detonantes").toString());
        ui->tableWidgetReglas->setItem(row, 2, itemDet);

        // Términos clave
        QTableWidgetItem *itemTerm = new QTableWidgetItem(q.value("terminos_clave").toString());
        ui->tableWidgetReglas->setItem(row, 3, itemTerm);

        // Activo (Checkbox)
        QTableWidgetItem *itemActivo = new QTableWidgetItem();
        itemActivo->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        itemActivo->setCheckState(q.value("activo").toInt() == 1 ? Qt::Checked : Qt::Unchecked);
        itemActivo->setTextAlignment(Qt::AlignCenter);
        ui->tableWidgetReglas->setItem(row, 4, itemActivo);

        row++;
    }
}

/**
 * @brief Guarda todos los registros de la tabla visual en la base de datos.
 */
void DialogConocimientoIA::guardarDatos()
{
    QSqlDatabase db = obtenerBdConocimiento();
    if (!db.isOpen()) {
        QMessageBox::critical(this, "Error", "Base de datos no disponible para guardar cambios.");
        return;
    }

    QSqlQuery q(db);
    for (int r = 0; r < ui->tableWidgetReglas->rowCount(); ++r) {
        int id = ui->tableWidgetReglas->item(r, 0) ? ui->tableWidgetReglas->item(r, 0)->text().toInt() : 0;
        QString cat = ui->tableWidgetReglas->item(r, 1) ? ui->tableWidgetReglas->item(r, 1)->text().trimmed() : "";
        QString det = ui->tableWidgetReglas->item(r, 2) ? ui->tableWidgetReglas->item(r, 2)->text().trimmed() : "";
        QString term = ui->tableWidgetReglas->item(r, 3) ? ui->tableWidgetReglas->item(r, 3)->text().trimmed() : "";
        int activo = (ui->tableWidgetReglas->item(r, 4) && ui->tableWidgetReglas->item(r, 4)->checkState() == Qt::Checked) ? 1 : 0;

        if (cat.isEmpty()) continue;

        if (id > 0) {
            // Actualizar
            q.prepare("UPDATE ia_conocimiento SET categoria = :cat, detonantes = :det, "
                      "terminos_clave = :term, activo = :act WHERE id = :id");
            q.bindValue(":cat", cat);
            q.bindValue(":det", det);
            q.bindValue(":term", term);
            q.bindValue(":act", activo);
            q.bindValue(":id", id);
            q.exec();
        } else {
            // Insertar nuevo
            q.prepare("INSERT INTO ia_conocimiento (categoria, detonantes, terminos_clave, activo) "
                      "VALUES (:cat, :det, :term, :act)");
            q.bindValue(":cat", cat);
            q.bindValue(":det", det);
            q.bindValue(":term", term);
            q.bindValue(":act", activo);
            if (q.exec()) {
                int nuevoId = q.lastInsertId().toInt();
                if (ui->tableWidgetReglas->item(r, 0)) {
                    ui->tableWidgetReglas->item(r, 0)->setText(QString::number(nuevoId));
                }
            }
        }
    }

    emit conocimientoModificado();
}

/**
 * @brief Abre diálogo modal para crear una nueva regla de salud usando DialogReglaSalud (.ui).
 */
void DialogConocimientoIA::on_pushButtonAnadir_clicked()
{
    DialogReglaSalud dlg(this, false);
    if (dlg.exec() == QDialog::Accepted) {
        QString cat = dlg.categoria();
        QString det = dlg.detonantes();
        QString term = dlg.terminos();

        if (cat.isEmpty()) {
            QMessageBox::warning(this, "Aviso", "La categoría no puede estar vacía.");
            return;
        }

        int row = ui->tableWidgetReglas->rowCount();
        ui->tableWidgetReglas->insertRow(row);
        ui->tableWidgetReglas->setItem(row, 0, new QTableWidgetItem("0")); // ID pendiente
        ui->tableWidgetReglas->setItem(row, 1, new QTableWidgetItem(cat));
        ui->tableWidgetReglas->setItem(row, 2, new QTableWidgetItem(det));
        ui->tableWidgetReglas->setItem(row, 3, new QTableWidgetItem(term));

        QTableWidgetItem *itemActivo = new QTableWidgetItem();
        itemActivo->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        itemActivo->setCheckState(Qt::Checked);
        itemActivo->setTextAlignment(Qt::AlignCenter);
        ui->tableWidgetReglas->setItem(row, 4, itemActivo);

        guardarDatos();
    }
}

/**
 * @brief Abre diálogo modal para editar la regla seleccionada usando DialogReglaSalud (.ui).
 */
void DialogConocimientoIA::on_pushButtonEditar_clicked()
{
    int row = ui->tableWidgetReglas->currentRow();
    if (row < 0) {
        QMessageBox::information(this, "Aviso", "Selecciona una fila para editar.");
        return;
    }

    QString cat = ui->tableWidgetReglas->item(row, 1) ? ui->tableWidgetReglas->item(row, 1)->text() : "";
    QString det = ui->tableWidgetReglas->item(row, 2) ? ui->tableWidgetReglas->item(row, 2)->text() : "";
    QString term = ui->tableWidgetReglas->item(row, 3) ? ui->tableWidgetReglas->item(row, 3)->text() : "";

    DialogReglaSalud dlg(this, true);
    dlg.setDatos(cat, det, term);

    if (dlg.exec() == QDialog::Accepted) {
        if (ui->tableWidgetReglas->item(row, 1)) ui->tableWidgetReglas->item(row, 1)->setText(dlg.categoria());
        if (ui->tableWidgetReglas->item(row, 2)) ui->tableWidgetReglas->item(row, 2)->setText(dlg.detonantes());
        if (ui->tableWidgetReglas->item(row, 3)) ui->tableWidgetReglas->item(row, 3)->setText(dlg.terminos());
        guardarDatos();
    }
}

/**
 * @brief Permite editar al hacer doble clic en una fila.
 */
void DialogConocimientoIA::on_tableWidgetReglas_cellDoubleClicked(int row, int column)
{
    Q_UNUSED(column);
    ui->tableWidgetReglas->selectRow(row);
    on_pushButtonEditar_clicked();
}

/**
 * @brief Elimina la regla seleccionada de la base de datos.
 */
void DialogConocimientoIA::on_pushButtonEliminar_clicked()
{
    int row = ui->tableWidgetReglas->currentRow();
    if (row < 0) {
        QMessageBox::information(this, "Aviso", "Selecciona una regla para eliminar.");
        return;
    }

    int id = ui->tableWidgetReglas->item(row, 0) ? ui->tableWidgetReglas->item(row, 0)->text().toInt() : 0;
    QString cat = ui->tableWidgetReglas->item(row, 1) ? ui->tableWidgetReglas->item(row, 1)->text() : "";

    if (QMessageBox::question(this, "Confirmar eliminación",
                              QString("¿Seguro que deseas eliminar la regla '%1'?").arg(cat),
                              QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
        if (id > 0) {
            QSqlDatabase db = obtenerBdConocimiento();
            if (db.isOpen()) {
                QSqlQuery q(db);
                q.prepare("DELETE FROM ia_conocimiento WHERE id = :id");
                q.bindValue(":id", id);
                q.exec();
            }
        }
        ui->tableWidgetReglas->removeRow(row);
        emit conocimientoModificado();
    }
}

/**
 * @brief Restablece la base de datos a los 10 grupos clínicos predeterminados.
 */
void DialogConocimientoIA::on_pushButtonRestablecer_clicked()
{
    if (QMessageBox::question(this, "Restablecer reglas",
                              "¿Deseas restablecer todas las reglas a los valores de fitoterapia predeterminados?",
                              QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
        return;
    }

    QSqlDatabase db = obtenerBdConocimiento();
    if (!db.isOpen()) return;

    QSqlQuery q(db);
    q.exec("DELETE FROM ia_conocimiento");

    for (const ReglaDefault &regla : REGLAS_POR_DEFECTO) {
        QSqlQuery ins(db);
        ins.prepare("INSERT INTO ia_conocimiento (categoria, detonantes, terminos_clave, activo) "
                    "VALUES (:cat, :det, :term, 1)");
        ins.bindValue(":cat", QString::fromUtf8(regla.categoria));
        ins.bindValue(":det", QString::fromUtf8(regla.detonantes));
        ins.bindValue(":term", QString::fromUtf8(regla.terminos_clave));
        ins.exec();
    }

    cargarDatos();
    emit conocimientoModificado();
    QMessageBox::information(this, "Completado", "Reglas restablecidas correctamente.");
}

/**
 * @brief Guarda los cambios y notifica al motor IA.
 */
void DialogConocimientoIA::on_pushButtonGuardar_clicked()
{
    guardarDatos();
    QMessageBox::information(this, "Guardado", "Base de conocimiento actualizada con éxito.");
}

/**
 * @brief Cierra el diálogo.
 */
void DialogConocimientoIA::on_pushButtonCerrar_clicked()
{
    accept();
}

/**
 * @brief Actualiza la etiqueta informativa con el estado de la caché en memoria y su fecha.
 */
void DialogConocimientoIA::actualizarEstadoIndiceUI()
{
    IndexadorEmbeddings *idx = IndexadorEmbeddings::instancia();
    int total = idx->totalEnCache();
    int dims = idx->dimensionesEnCache();
    QString modeloEmb = IndexadorEmbeddings::obtenerModeloEmbeddings();
    QDateTime f = idx->fechaUltimaActualizacion();

    if (total > 0) {
        QString fechaStr = f.isValid() ? f.toString("yyyy-MM-dd HH:mm") : "Recién cargado";
        QString dimStr = dims > 0 ? QString(" (%1d)").arg(dims) : QString();
        ui->labelEstadoIndice->setText(QString("🟢 Índice activo en RAM: <b>%1</b> elementos · Modelo: <b>%2</b>%3 · Última actualización: %4")
                                           .arg(total).arg(modeloEmb, dimStr, fechaStr));
    } else {
        ui->labelEstadoIndice->setText(QString("⚪ Índice en RAM no inicializado (Modelo: <b>%1</b>). Pulsa 'Regenerar Índice Semántico'.")
                                           .arg(modeloEmb));
    }

    if (idx->estaIndexando()) {
        ui->pushButtonRegenerarIndice->setText("⏹️ Cancelar Indexación");
        ui->pushButtonForzarIndice->setEnabled(false);
        ui->progressBarIndice->setVisible(true);
    } else {
        ui->pushButtonRegenerarIndice->setText("⚡ Regenerar Índice Semántico");
        ui->pushButtonRegenerarIndice->setEnabled(true);
        ui->pushButtonForzarIndice->setEnabled(true);
    }
}

/**
 * @brief Inicia o cancela la reindexación semántica vectorial en segundo plano.
 */
void DialogConocimientoIA::on_pushButtonRegenerarIndice_clicked()
{
    IndexadorEmbeddings *idx = IndexadorEmbeddings::instancia();
    if (idx->estaIndexando()) {
        if (QMessageBox::question(this, "Cancelar Indexación",
                                  "¿Deseas detener el proceso de indexación en segundo plano?",
                                  QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
            idx->cancelarReindexacion();
            ui->pushButtonRegenerarIndice->setEnabled(false);
            ui->labelEstadoIndice->setText("Cancelando proceso...");
        }
        return;
    }

    ui->progressBarIndice->setValue(0);
    ui->progressBarIndice->setVisible(true);
    ui->pushButtonRegenerarIndice->setText("⏹️ Cancelar Indexación");
    ui->pushButtonForzarIndice->setEnabled(false);
    ui->labelEstadoIndice->setText("Iniciando indexación vectorial con Ollama...");

    idx->iniciarReindexacionAsync(false);
}

/**
 * @brief Vacía todos los embeddings previos y lanza una regeneración completa desde cero.
 */
void DialogConocimientoIA::on_pushButtonForzarIndice_clicked()
{
    IndexadorEmbeddings *idx = IndexadorEmbeddings::instancia();
    if (idx->estaIndexando()) return;

    QString modeloEmb = IndexadorEmbeddings::obtenerModeloEmbeddings();
    if (QMessageBox::question(
            this,
            "Forzar Regeneración Completa",
            QString("Se eliminarán todos los vectores actuales y se recalculará el catálogo completo y las áreas de conocimiento desde cero usando '%1'.\n\n¿Deseas continuar?")
                .arg(modeloEmb),
            QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
        return;
    }

    ui->progressBarIndice->setValue(0);
    ui->progressBarIndice->setVisible(true);
    ui->pushButtonRegenerarIndice->setText("⏹️ Cancelar Indexación");
    ui->pushButtonForzarIndice->setEnabled(false);
    ui->labelEstadoIndice->setText(QString("Regenerando índice completo desde cero con %1...").arg(modeloEmb));

    idx->iniciarReindexacionAsync(true);
}

/**
 * @brief Actualiza la barra de progreso y estado conforme avanza el proceso por lotes.
 */
void DialogConocimientoIA::onProgresoIndice(int actual, int total, const QString &mensaje)
{
    ui->progressBarIndice->setVisible(true);
    if (total > 0) {
        ui->progressBarIndice->setMaximum(total);
        ui->progressBarIndice->setValue(actual);
    }
    ui->labelEstadoIndice->setText(mensaje);
}

/**
 * @brief Gestiona el término del hilo de indexación.
 */
void DialogConocimientoIA::onIndexacionFinalizada(bool exito, const QString &resumen)
{
    ui->progressBarIndice->setVisible(false);
    ui->pushButtonRegenerarIndice->setText("⚡ Regenerar Índice Semántico");
    ui->pushButtonRegenerarIndice->setEnabled(true);
    ui->pushButtonForzarIndice->setEnabled(true);

    actualizarEstadoIndiceUI();

    if (exito) {
        QMessageBox::information(this, "Índice Semántico Actualizado", resumen);
    } else {
        QMessageBox::warning(this, "Aviso de Indexación", resumen);
    }
}

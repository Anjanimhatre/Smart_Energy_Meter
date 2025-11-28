# train_daily_model.py
import os
import sys
import math
import joblib
import numpy as np
import pandas as pd
import matplotlib.pyplot as plt
from datetime import datetime
from sklearn.model_selection import train_test_split, learning_curve
from sklearn.preprocessing import StandardScaler
from sklearn.ensemble import RandomForestRegressor
from sklearn.metrics import mean_absolute_error, r2_score

# Try XGBoost first for best performance; fallback to RandomForest
USE_XGBOOST = False
try:
    from xgboost import XGBRegressor
    USE_XGBOOST = True
except Exception:
    USE_XGBOOST = False

# ---------- USER CONFIG ----------
CSV_PATH = "data.csv"        # <-- put your CSV filename here
TARIFF_RPKWH = 3.0           # ₹ per kWh (as you requested)
OUTPUT_DIR = "static"        # where plots and models will be saved
# Standby threshold to consider "active" sample (W)
ACTIVE_POWER_THRESHOLD_W = 0.1

os.makedirs(OUTPUT_DIR, exist_ok=True)

# ---------- READ CSV ----------
if not os.path.exists(CSV_PATH):
    print(f"CSV file '{CSV_PATH}' not found. Please place your CSV in this folder and rerun.")
    sys.exit(1)

print("Reading CSV:", CSV_PATH)
df = pd.read_csv(CSV_PATH)

# Expecting columns: Timestamp_s, Voltage_V, Current_A, Power_W, Motor, LED, energy_Wh
required = ['Timestamp_s','Voltage_V','Current_A','Power_W','Motor','LED','energy_Wh']
for c in required:
    if c not in df.columns:
        print("Missing column in CSV:", c)
        sys.exit(1)

# convert timestamp to datetime date
df['Timestamp_s'] = pd.to_numeric(df['Timestamp_s'], errors='coerce')
df = df.dropna(subset=['Timestamp_s'])
df['ts'] = pd.to_datetime(df['Timestamp_s'], unit='s')
df['date'] = df['ts'].dt.date

# ---------- AGGREGATE PER DAY ----------
# For each date compute:
# - sum_energy_Wh (sum of energy_Wh)
# - daily_kWh = sum_energy_Wh / 1000
# - avg_power, std_power, max_power
# - avg_voltage, avg_current
# - motor_frac (fraction of samples where Motor==1)
# - led_frac
# - active_hours (samples where Power_W > threshold) / 3600
groups = df.groupby('date')

records = []
for date, g in groups:
    sum_energy_Wh = g['energy_Wh'].sum()
    daily_kWh = sum_energy_Wh / 1000.0
    avg_power = g['Power_W'].mean()
    std_power = g['Power_W'].std(ddof=0) if len(g) > 1 else 0.0
    max_power = g['Power_W'].max()
    avg_voltage = g['Voltage_V'].mean()
    avg_current = g['Current_A'].mean()
    motor_frac = float((g['Motor'] == 1).sum()) / len(g)
    led_frac = float((g['LED'] == 1).sum()) / len(g)
    active_seconds = (g['Power_W'] > ACTIVE_POWER_THRESHOLD_W).sum()
    usage_hours = active_seconds / 3600.0
    daily_bill = daily_kWh * TARIFF_RPKWH

    records.append({
        'date': date,
        'daily_kWh': daily_kWh,
        'daily_bill': daily_bill,
        'avg_power': avg_power,
        'std_power': 0.0 if math.isnan(std_power) else std_power,
        'max_power': max_power,
        'avg_voltage': avg_voltage,
        'avg_current': avg_current,
        'motor_frac': motor_frac,
        'led_frac': led_frac,
        'usage_hours': usage_hours,
        'tariff': TARIFF_RPKWH
    })

daily_df = pd.DataFrame.from_records(records)
daily_df = daily_df.sort_values('date').reset_index(drop=True)

if len(daily_df) < 10:
    print(f"Warning: only {len(daily_df)} daily samples available. More days -> better model accuracy.")

print("Aggregated days:", len(daily_df))
print(daily_df.head())

# ---------- FEATURES & TARGET ----------
FEATURES = ['avg_power','std_power','max_power','avg_voltage','avg_current',
            'motor_frac','led_frac','usage_hours','tariff']
TARGET = 'daily_kWh'   # we'll train to predict daily kWh then compute bill deterministically

X = daily_df[FEATURES].values
y = daily_df[TARGET].values

# ---------- Train / Test Split ----------
X_train, X_test, y_train, y_test = train_test_split(X, y, test_size=0.18, random_state=42)

# ---------- Scaling ----------
scaler = StandardScaler().fit(X_train)
X_train_s = scaler.transform(X_train)
X_test_s = scaler.transform(X_test)

# ---------- Model ----------
if USE_XGBOOST:
    print("Using XGBoost Regressor")
    model = XGBRegressor(n_estimators=300, max_depth=6, learning_rate=0.05, objective='reg:squarederror', random_state=42)
else:
    print("XGBoost not available — using RandomForestRegressor")
    model = RandomForestRegressor(n_estimators=300, max_depth=12, random_state=42, n_jobs=-1)

model.fit(X_train_s, y_train)

# ---------- Predict & Evaluate ----------
y_pred = model.predict(X_test_s)
mae = mean_absolute_error(y_test, y_pred)
r2 = r2_score(y_test, y_pred)
print(f"\nModel evaluation on test set:")
print(f" MAE (kWh/day): {mae:.4f}")
print(f" R^2 score: {r2:.4f}")

# Convert to currency for easier intuition
mae_currency = mae * TARIFF_RPKWH
print(f" MAE in currency (₹/day): {mae_currency:.3f} at tariff ₹{TARIFF_RPKWH}/kWh")

# ---------- Save model + scaler ----------
joblib.dump(scaler, os.path.join(OUTPUT_DIR, "scaler_daily.pkl"))
joblib.dump(model, os.path.join(OUTPUT_DIR, "daily_kwh_model.pkl"))
print("Saved scaler and model to", OUTPUT_DIR)

# ---------- Plotting: Pred vs Actual ----------
plt.figure(figsize=(7,6))
plt.scatter(y_test, y_pred, alpha=0.7, edgecolors='k')
mn = min(y_test.min(), y_pred.min())
mx = max(y_test.max(), y_pred.max())
plt.plot([mn, mx], [mn, mx], 'r--', linewidth=1)
plt.xlabel("Actual daily kWh")
plt.ylabel("Predicted daily kWh")
plt.title("Predicted vs Actual (Daily kWh)")
plt.grid(True)
plt.tight_layout()
plt.savefig(os.path.join(OUTPUT_DIR, "pred_vs_actual_kwh.png"), dpi=300)
plt.show()
plt.close()

# ---------- Plot: Absolute Error ----------
errors = np.abs(y_test - y_pred)
plt.figure(figsize=(7,4))
plt.plot(errors, marker='o', linestyle='-', alpha=0.8)
plt.xlabel("Test sample index")
plt.ylabel("Absolute error (kWh)")
plt.title("Absolute Prediction Error (kWh/day)")
plt.grid(True)
plt.tight_layout()
plt.savefig(os.path.join(OUTPUT_DIR, "pred_error_kwh.png"), dpi=300)
plt.show()
plt.close()

# ---------- Learning curve (R^2) ----------
train_sizes, train_scores, test_scores = learning_curve(
    model, X_train_s, y_train, cv=5, scoring='r2',
    train_sizes=[0.2,0.4,0.6,0.8,1.0], n_jobs=-1
)
train_mean = train_scores.mean(axis=1)
train_std  = train_scores.std(axis=1)
test_mean  = test_scores.mean(axis=1)
test_std   = test_scores.std(axis=1)

plt.figure(figsize=(7,5))
plt.plot(train_sizes, train_mean, 'o-', color='red', label='Train R²')
plt.fill_between(train_sizes, train_mean - train_std, train_mean + train_std, alpha=0.1, color='red')
plt.plot(train_sizes, test_mean, 'o-', color='green', label='Validation R²')
plt.fill_between(train_sizes, test_mean - test_std, test_mean + test_std, alpha=0.1, color='green')
plt.xlabel("Training samples")
plt.ylabel("R² Score")
plt.title("Learning Curve (R²)")
plt.legend()
plt.grid(True)
plt.tight_layout()
plt.savefig(os.path.join(OUTPUT_DIR, "learning_curve_kwh.png"), dpi=300)
plt.show()
plt.close()

# ---------- Save predictions to CSV for analysis ----------
test_dates = daily_df.loc[X_test_s.shape[0]*0:,:] if False else None
out_df = pd.DataFrame({
    'actual_kWh': y_test,
    'predicted_kWh': y_pred,
    'abs_error_kWh': errors
})
out_df.to_csv(os.path.join(OUTPUT_DIR, "daily_predictions.csv"), index=False)
print("Saved prediction CSV to", os.path.join(OUTPUT_DIR, "daily_predictions.csv"))

# ---------- Also save daily bill related file ----------
out_df_bill = out_df.copy()
out_df_bill['actual_bill_Rs'] = out_df_bill['actual_kWh'] * TARIFF_RPKWH
out_df_bill['predicted_bill_Rs'] = out_df_bill['predicted_kWh'] * TARIFF_RPKWH
out_df_bill.to_csv(os.path.join(OUTPUT_DIR, "daily_predictions_bill.csv"), index=False)
print("Saved daily bill csv to", os.path.join(OUTPUT_DIR, "daily_predictions_bill.csv"))

print("\nDone. Plots and models are in the folder:", OUTPUT_DIR)
